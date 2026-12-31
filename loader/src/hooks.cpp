#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <MinHook.h>
#include <cubays/cubays.h>
#include "minhook/src/hde/hde64.h"
#include "hooks.h"
#include "log.h"
#include "rtti_index.h"
#include "runtime.h"
#include "thread_context.h"
#include "watchdog.h"

#pragma comment(lib, "version.lib")

namespace cucu::hooks {

namespace {

constexpr size_t kMaxPatchSize = 64;
constexpr size_t kMaxBatchSize = 64;
constexpr LONG kStatusNoMoreEntries = static_cast<LONG>(0x8000001A);
constexpr ULONG kThreadBasicInformation = 0;
constexpr ULONG kThreadIsTerminated = 20;

using NtGetNextThreadFn = LONG(NTAPI*)(HANDLE processHandle, HANDLE threadHandle,
                                       ACCESS_MASK desiredAccess, ULONG handleAttributes,
                                       ULONG flags, PHANDLE newThreadHandle);
using NtQueryInformationThreadFn = LONG(NTAPI*)(HANDLE threadHandle, ULONG infoClass,
                                                PVOID info, ULONG infoLen, PULONG retLen);

struct ThreadBasicInfo {
    LONG      exitStatus;
    uint32_t  pad0;
    void*     tebBase;
    void*     uniqueProcess;
    void*     uniqueThread;
    uintptr_t affinityMask;
    int32_t   priority;
    int32_t   basePriority;
};
static_assert(sizeof(ThreadBasicInfo) == 0x30, "THREAD_BASIC_INFORMATION x64 layout");

struct NtApi {
    NtGetNextThreadFn          getNextThread = nullptr;
    NtQueryInformationThreadFn queryThread = nullptr;
    size_t                     pageSize = 4096;
};

const NtApi& ntApi()
{
    static NtApi api = [] {
        NtApi a{};
        if (HMODULE nt = GetModuleHandleW(L"ntdll.dll")) {
            a.getNextThread = reinterpret_cast<NtGetNextThreadFn>(GetProcAddress(nt, "NtGetNextThread"));
            a.queryThread = reinterpret_cast<NtQueryInformationThreadFn>(GetProcAddress(nt, "NtQueryInformationThread"));
        }
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        if (si.dwPageSize >= 4096 && (si.dwPageSize & (si.dwPageSize - 1)) == 0)
            a.pageSize = si.dwPageSize;
        return a;
    }();
    return api;
}

struct HookRange {
    uintptr_t begin = 0;
    uintptr_t end = 0;
    uintptr_t target = 0;
    uintptr_t origTarget = 0;
    std::string what;
    std::string owner;
    bool isMod = false;
    bool keepOnExit = false;
    bool chained = false;       // on the chain of its function (hookChained*, installCoreBatch); install() hooks are not
    void** origVar = nullptr;   // the mod's `original` variable (its detour calls through it)
    void*  tramp = nullptr;     // what MinHook stored there: the trampoline into the hooked function
    uint32_t start = 0;         // the open mod start (ModStart::id) it was created in and is not enabled for yet; 0 = none
};

// A mod's start (CubaysModMain) that is running. Its hooks wait for one freeze (enableWaitingLocked).
struct ModStart {
    uint32_t    id = 0;
    std::string owner;
    DWORD       thread = 0;     // only hooks from this thread wait
    std::string failed;         // why its hooks could not be enabled; it creates no more, none of the waiting ones is enabled
};

struct PatchRecord {
    int handle = 0;
    uintptr_t target = 0;
    size_t size = 0;
    std::string owner;
    std::string label;
    std::array<uint8_t, kMaxPatchSize> original{};
    std::array<uint8_t, kMaxPatchSize> replacement{};
};

LoaderMutex g_patchMx;     // a LoaderMutex: a fault while it is held (threads frozen) is never taken by a guard
std::vector<HookRange> g_hookRanges;
std::vector<PatchRecord> g_patches;
std::map<uintptr_t, uintptr_t> g_outermost;   // original target -> last chained detour
struct CoreHook { uintptr_t target; bool held; bool enabled; };
std::vector<CoreHook> g_coreHooks;            // install() targets, in order; held: never enabled (holdCoreHooksFrom)
std::vector<ModStart> g_starts;               // innermost last: the only one with hooks still to be enabled
uint32_t g_nextStart = 1;
std::atomic<size_t> g_waiting{ 0 };           // g_hookRanges rows with a start; written under g_patchMx
int g_nextPatchHandle = 1;

bool rangesOverlap(uintptr_t a0, uintptr_t a1, uintptr_t b0, uintptr_t b1)
{
    return a0 < b1 && b0 < a1;
}

bool isExecProtect(DWORD prot)
{
    if (prot & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    DWORD base = prot & 0xFF;
    return base == PAGE_EXECUTE || base == PAGE_EXECUTE_READ ||
           base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
}

bool isReadableProtect(DWORD prot)
{
    if (prot & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    DWORD base = prot & 0xFF;
    return base == PAGE_READONLY || base == PAGE_READWRITE || base == PAGE_WRITECOPY ||
           base == PAGE_EXECUTE_READ || base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
}

bool isExecutableRange(uintptr_t addr, size_t size)
{
    if (!addr || size == 0 || UINTPTR_MAX - addr < size) return false;
    uintptr_t cur = addr;
    uintptr_t end = addr + size;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery((LPCVOID)cur, &mbi, sizeof mbi)) return false;
        if (mbi.State != MEM_COMMIT || !isExecProtect(mbi.Protect)) return false;
        uintptr_t regionEnd = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        if (regionEnd <= cur) return false;
        cur = regionEnd;
    }
    return true;
}

size_t readableSpan(uintptr_t addr, size_t maxBytes)
{
    if (!addr || maxBytes == 0) return 0;
    size_t total = 0;
    uintptr_t cur = addr;
    while (total < maxBytes) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery((LPCVOID)cur, &mbi, sizeof mbi)) break;
        if (mbi.State != MEM_COMMIT || !isReadableProtect(mbi.Protect)) break;
        uintptr_t regionEnd = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        if (regionEnd <= cur) break;
        size_t chunk = std::min<size_t>(maxBytes - total, regionEnd - cur);
        total += chunk;
        cur += chunk;
    }
    return total;
}

bool isPaddingBytes(const uint8_t* p, size_t n)
{
    if (n == 0) return true;
    if (p[0] != 0x00 && p[0] != 0x90 && p[0] != 0xCC) return false;
    for (size_t i = 1; i < n; ++i) if (p[i] != p[0]) return false;
    return true;
}

// Computes the exact byte range MinHook modifies/relocates when hooking `target`
// (matching MinHook's CreateTrampolineFunction: relocated prologue instructions,
// or [target - 5, target + max(pos, 2)) when hot-patch-above is used).
void computeHookRange(uintptr_t target, uintptr_t& outBegin, uintptr_t& outEnd)
{
    constexpr size_t kJmpRel = 5;
    uint8_t code[48]{};
    size_t avail = readableSpan(target, sizeof code);
    if (avail == 0 || !safeCopy((const void*)target, code, avail)) {
        outBegin = target;
        outEnd = target + kJmpRel;
        return;
    }

    size_t pos = 0;
    uintptr_t jmpDest = 0;
    bool finished = false;
    while (!finished && pos < 32 && pos < avail) {
        if (pos >= kJmpRel) break;
        hde64s hs{};
        unsigned int len = hde64_disasm(code + pos, &hs);
        if ((hs.flags & F_ERROR) || len == 0 || pos + len > avail) {
            outBegin = (pos < kJmpRel && target >= kJmpRel) ? target - kJmpRel : target;
            outEnd = target + std::max(pos, kJmpRel);
            return;
        }
        uintptr_t insn = target + pos;
        if ((hs.modrm & 0xC7) == 0x05 && hs.opcode == 0xFF && hs.modrm_reg == 4) {
            finished = true;
        } else if ((hs.opcode & 0xFD) == 0xE9) {
            uintptr_t dest = insn + len + (hs.opcode == 0xEB ? (intptr_t)(int8_t)hs.imm.imm8
                                                             : (intptr_t)(int32_t)hs.imm.imm32);
            if (dest >= target && dest < target + kJmpRel) {
                if (jmpDest < dest) jmpDest = dest;
            } else {
                finished = (insn >= jmpDest);
            }
        } else if ((hs.opcode & 0xF0) == 0x70 || (hs.opcode & 0xFC) == 0xE0 || (hs.opcode2 & 0xF0) == 0x80) {
            uintptr_t dest = insn + len + (((hs.opcode & 0xF0) == 0x70 || (hs.opcode & 0xFC) == 0xE0)
                                               ? (intptr_t)(int8_t)hs.imm.imm8
                                               : (intptr_t)(int32_t)hs.imm.imm32);
            if (dest >= target && dest < target + kJmpRel) {
                if (jmpDest < dest) jmpDest = dest;
            }
        } else if ((hs.opcode & 0xFE) == 0xC2) {
            finished = (insn >= jmpDest);
        }
        pos += len;
    }

    if (pos < kJmpRel && (avail < kJmpRel || !isPaddingBytes(code + pos, kJmpRel - pos))) {
        outBegin = target >= kJmpRel ? target - kJmpRel : 0;
        outEnd = target + std::max<size_t>(pos, 2);
    } else {
        outBegin = target;
        outEnd = target + std::max(pos, kJmpRel);
    }
}

std::string hexBytes(const uint8_t* p, size_t n)
{
    std::string out;
    out.reserve(n * 3);
    for (size_t i = 0; i < n; ++i) {
        char b[4];
        snprintf(b, sizeof b, i ? " %02X" : "%02X", p[i]);
        out += b;
    }
    return out;
}

bool isThreadExited(HANDLE h)
{
    DWORD ec = 0;
    return GetExitCodeThread(h, &ec) && ec != STILL_ACTIVE;
}

// A thread that refuses to be suspended because it is being ended (TerminateThread, or its own exit) but has not had the
// CPU to finish: it counts as alive until its exit code is final, and at a low priority on a busy machine that takes
// seconds. The mark alone does not make it safe to ignore: right after it is set the thread can still run its own code
// for some microseconds. So it is raised to finish now, and the caller waits for it. The new priority is not taken back:
// the thread ends. Null when the thread is not marked, or cannot be opened for this. No allocation, no lock.
HANDLE openEndingThread(HANDLE h)
{
    HANDLE own = OpenThread(SYNCHRONIZE | THREAD_QUERY_INFORMATION | THREAD_SET_LIMITED_INFORMATION, FALSE, GetThreadId(h));
    if (!own) return nullptr;
    ULONG terminated = 0;
    if (ntApi().queryThread(own, kThreadIsTerminated, &terminated, sizeof terminated, nullptr) < 0 || !terminated) {
        CloseHandle(own);
        return nullptr;
    }
    if (GetThreadPriority(own) <= THREAD_PRIORITY_NORMAL) SetThreadPriority(own, THREAD_PRIORITY_TIME_CRITICAL);
    return own;
}

struct FrozenWriteItem {
    uintptr_t      addr = 0;
    const uint8_t* expected = nullptr;
    const uint8_t* replacement = nullptr;
    size_t         size = 0;
};

// Plain SEH helper (no C++ destructors): scans a suspended thread's committed stack
// [max(rsp, StackLimit), StackBase) ONCE for any return address strictly inside
// (items[i].addr, items[i].addr + items[i].size) for any multi-byte item.
// Zero locks (unlike RtlLookupFunctionEntry). Returns false if stack bounds could not be read.
bool stackHitsAnyRangeGuarded(const void* tebBase, uintptr_t rsp,
                              const FrozenWriteItem* items, size_t count, bool* outHit)
{
    *outHit = false;
    bool anyMulti = false;
    for (size_t i = 0; i < count; ++i) {
        if (items[i].size > 1) { anyMulti = true; break; }
    }
    if (!anyMulti) return true;
    if (!tebBase) return false;
    __try {
        const auto* tib = static_cast<const NT_TIB*>(tebBase);
        uintptr_t stackBase = reinterpret_cast<uintptr_t>(tib->StackBase);
        uintptr_t stackLimit = reinterpret_cast<uintptr_t>(tib->StackLimit);
        if (!stackBase || stackBase <= stackLimit) return false;
        if (rsp >= stackBase) return true;
        uintptr_t lo = (rsp >= stackLimit) ? rsp : stackLimit;
        lo &= ~(uintptr_t)7;
        if (lo < stackLimit) lo = stackLimit;
        uintptr_t hi = stackBase;
        constexpr uintptr_t kMaxScanBytes = 1024 * 1024;
        if (hi - lo > kMaxScanBytes) hi = lo + kMaxScanBytes;
        for (uintptr_t p = lo; p + sizeof(uintptr_t) <= hi; p += sizeof(uintptr_t)) {
            uintptr_t v = *reinterpret_cast<const uintptr_t*>(p);
            for (size_t i = 0; i < count; ++i) {
                if (items[i].size > 1 && v > items[i].addr && v < items[i].addr + items[i].size) {
                    *outHit = true;
                    return true;
                }
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void restoreProtGuarded(uintptr_t addr, size_t len, DWORD prot)
{
    __try {
        DWORD dummy = 0;
        VirtualProtect((LPVOID)addr, len, prot, &dummy);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void writeBytesRaw(uintptr_t addr, const uint8_t* src, size_t size)
{
    if (size == 1) {
        *(volatile uint8_t*)addr = src[0];
    } else if (size == 2 && (addr & 1) == 0) {
        uint16_t v; memcpy(&v, src, 2);
        *(volatile uint16_t*)addr = v;
    } else if (size == 4 && (addr & 3) == 0) {
        uint32_t v; memcpy(&v, src, 4);
        *(volatile uint32_t*)addr = v;
    } else if (size == 8 && (addr & 7) == 0) {
        uint64_t v; memcpy(&v, src, 8);
        *(volatile uint64_t*)addr = v;
    } else {
        memcpy((void*)addr, src, size);
    }
}

void rollbackWrittenGuarded(const FrozenWriteItem* items, size_t writtenCount)
{
    const HANDLE selfProc = GetCurrentProcess();
    for (size_t i = writtenCount; i-- > 0;) {
        __try {
            writeBytesRaw(items[i].addr, items[i].expected, items[i].size);
            MemoryBarrier();
            FlushInstructionCache(selfProc, (LPCVOID)items[i].addr, items[i].size);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

// Plain SEH helper (no C++ destructors): deduplicates and protects every OS page touched
// by `items[0..count-1]`, verifies ALL `expected` bytes before writing ANY byte, writes all
// items atomically with in-freeze rollback on fault, flushes I-cache, and restores every
// unique page's true original protection. Guaranteed never to throw out of writeCodeBatchFrozen().
int applyFrozenBatchGuarded(const FrozenWriteItem* items, size_t count, size_t pageSize)
{
    if (count == 0 || count > kMaxBatchSize) return CU_PATCH_ERR_INVALID;

    const uintptr_t pageMask = ~(uintptr_t)(pageSize - 1);
    uintptr_t pages[kMaxBatchSize * 2]{};
    DWORD     oldProts[kMaxBatchSize * 2]{};
    size_t    nPages = 0;

    auto addPage = [&](uintptr_t pageBase) {
        for (size_t p = 0; p < nPages; ++p) {
            if (pages[p] == pageBase) return;
        }
        if (nPages < kMaxBatchSize * 2) pages[nPages++] = pageBase;
    };

    for (size_t i = 0; i < count; ++i) {
        uintptr_t p0 = items[i].addr & pageMask;
        uintptr_t p1 = (items[i].addr + items[i].size - 1) & pageMask;
        addPage(p0);
        if (p1 != p0) addPage(p1);
    }

    size_t protCount = 0;
    __try {
        for (size_t p = 0; p < nPages; ++p) {
            if (!VirtualProtect((LPVOID)pages[p], pageSize, PAGE_EXECUTE_READWRITE, &oldProts[p])) {
                for (size_t q = protCount; q-- > 0;) restoreProtGuarded(pages[q], pageSize, oldProts[q]);
                return CU_PATCH_ERR_FAILED;
            }
            ++protCount;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        for (size_t q = protCount; q-- > 0;) restoreProtGuarded(pages[q], pageSize, oldProts[q]);
        return CU_PATCH_ERR_FAILED;
    }

    const HANDLE selfProc = GetCurrentProcess();
    int rc = CU_PATCH_ERR_FAILED;
    size_t writtenCount = 0;
    __try {
        // Phase 1: verify EVERY site matches its expected bytes before modifying anything.
        bool allMatch = true;
        for (size_t i = 0; i < count; ++i) {
            if (memcmp((const void*)items[i].addr, items[i].expected, items[i].size) != 0) {
                allMatch = false;
                break;
            }
        }
        if (!allMatch) {
            rc = CU_PATCH_ERR_MISMATCH;
        } else {
            // Phase 2: write all sites, tracking count for exact rollback on any fault.
            for (size_t i = 0; i < count; ++i) {
                writeBytesRaw(items[i].addr, items[i].replacement, items[i].size);
                ++writtenCount;
            }
            MemoryBarrier();
            for (size_t i = 0; i < count; ++i) {
                FlushInstructionCache(selfProc, (LPCVOID)items[i].addr, items[i].size);
            }
            rc = CU_PATCH_OK;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (writtenCount > 0) rollbackWrittenGuarded(items, writtenCount);
        rc = CU_PATCH_ERR_FAILED;
    }

    for (size_t q = protCount; q-- > 0;) restoreProtGuarded(pages[q], pageSize, oldProts[q]);
    return rc;
}

// Why a freeze attempt was given up, and how long its slowest system call took. Filled while threads are suspended
// (plain data, no allocation); logged by logFreezeDiag once they run again, and only for a freeze that failed or was slow.
enum FreezeStep : uint8_t {
    kStepEnum, kStepSuspend, kStepGrow, kStepRounds, kStepContext, kStepRip, kStepTeb, kStepStack, kStepReturn, kStepCount
};
const char* const kFreezeStepNames[kStepCount] = {
    "thread list", "suspend", "list full", "new threads", "context", "instruction pointer", "stack bounds", "stack read", "return address"
};

struct FreezeDiag {
    struct Row { DWORD tid; uint8_t step; DWORD code; uint32_t hits; uintptr_t at; };
    Row      rows[8]{};
    size_t   nRows = 0;
    uint32_t attempts = 0;
    uint32_t steps[kStepCount]{};
    size_t   threads = 0;            // suspended in the last attempt
    double   slowMs = 0;             // the slowest single call
    DWORD    slowTid = 0;
    uint8_t  slowStep = 0;

    void fail(FreezeStep step, DWORD tid, DWORD code, uintptr_t at = 0)
    {
        ++steps[step];
        for (size_t i = 0; i < nRows; ++i)
            if (rows[i].tid == tid && rows[i].step == step) { ++rows[i].hits; rows[i].code = code; rows[i].at = at; return; }
        if (nRows < std::size(rows)) rows[nRows++] = { tid, step, code, 1, at };
    }
    void timed(FreezeStep step, DWORD tid, double ms)
    {
        if (ms > slowMs) { slowMs = ms; slowTid = tid; slowStep = step; }
    }
};

double msSince(LARGE_INTEGER t0)
{
    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return 1000.0 * (double)(now.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
}

std::string moduleOffset(uintptr_t at)
{
    char buf[MAX_PATH + 32];
    HMODULE mod = nullptr;
    wchar_t path[MAX_PATH]{};
    if (at && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)at, &mod) &&
        GetModuleFileNameW(mod, path, MAX_PATH)) {
        const wchar_t* name = wcsrchr(path, L'\\');
        snprintf(buf, sizeof buf, "%ls+0x%llx", name ? name + 1 : path, (unsigned long long)(at - (uintptr_t)mod));
    } else {
        snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)at);
    }
    return buf;
}

// The scheduler's state and wait reason of one of our threads (SystemProcessInformation); false when it is not listed.
bool threadState(DWORD tid, ULONG& state, ULONG& waitReason)
{
    using Fn = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
    static const Fn query = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
    if (!query) return false;
    struct ThreadRow { LARGE_INTEGER t[3]; ULONG waitTime; PVOID start; HANDLE pid, tid; LONG prio, basePrio; ULONG switches, state, reason; };
    struct ProcessRow { ULONG next, threads; uint8_t pad[0x48]; HANDLE pid; uint8_t pad2[0xA8]; };
    static_assert(sizeof(ThreadRow) == 0x50 && offsetof(ProcessRow, pid) == 0x50 && sizeof(ProcessRow) == 0x100, "SYSTEM_PROCESS_INFORMATION x64 layout");   // cubase-number-ok: Windows structure sizes
    std::vector<uint8_t> buf(1u << 20);
    ULONG need = 0;
    LONG st = query(5, buf.data(), (ULONG)buf.size(), &need);
    for (int i = 0; st == (LONG)0xC0000004 && i < 4; ++i) {
        buf.resize((size_t)need + (1u << 18));
        st = query(5, buf.data(), (ULONG)buf.size(), &need);
    }
    if (st < 0) return false;
    for (size_t off = 0;;) {
        const auto* p = reinterpret_cast<const ProcessRow*>(buf.data() + off);
        if ((DWORD)(uintptr_t)p->pid == GetCurrentProcessId()) {
            const auto* t = reinterpret_cast<const ThreadRow*>(p + 1);
            for (ULONG i = 0; i < p->threads; ++i)
                if ((DWORD)(uintptr_t)t[i].tid == tid) { state = t[i].state; waitReason = t[i].reason; return true; }
            return false;
        }
        if (!p->next) return false;
        off += p->next;
    }
}

std::string describeThread(DWORD tid)
{
    std::string out;
    char buf[160];
    ULONG state = 0, reason = 0;
    if (threadState(tid, state, reason)) snprintf(buf, sizeof buf, "state %lu wait %lu", state, reason);
    else snprintf(buf, sizeof buf, "no longer listed");
    out = buf;
    HANDLE h = OpenThread(THREAD_QUERY_INFORMATION | THREAD_GET_CONTEXT, FALSE, tid);   // the last call needs the second right
    if (!h) h = OpenThread(THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!h) {
        snprintf(buf, sizeof buf, ", not opened (%lu)", GetLastError());
        return out + buf;
    }
    const auto query = ntApi().queryThread;
    uintptr_t start = 0;
    ULONG terminated = 0, ioPending = 0;
    struct { PVOID arg; USHORT number; } last{};
    ThreadBasicInfo tbi{};
    query(h, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof start, nullptr);
    query(h, kThreadIsTerminated, &terminated, sizeof terminated, nullptr);
    query(h, 16 /* ThreadIsIoPending */, &ioPending, sizeof ioPending, nullptr);
    const LONG lastSt = query(h, 21 /* ThreadLastSystemCall */, &last, sizeof last, nullptr);
    query(h, kThreadBasicInformation, &tbi, sizeof tbi, nullptr);
    out += ", start " + moduleOffset(start);
    snprintf(buf, sizeof buf, ", exit code 0x%lx, terminated %lu, I/O pending %lu, last call ", (unsigned long)tbi.exitStatus, terminated, ioPending);
    out += buf;
    if (lastSt >= 0) snprintf(buf, sizeof buf, "0x%x", last.number);
    else snprintf(buf, sizeof buf, "unknown (0x%lx)", (unsigned long)lastSt);
    out += buf;
    PWSTR name = nullptr;
    if (SUCCEEDED(GetThreadDescription(h, &name)) && name) {
        if (*name) { snprintf(buf, sizeof buf, ", name '%ls'", name); out += buf; }
        LocalFree(name);
    }
    CloseHandle(h);
    return out;
}

void logFreezeDiag(const FreezeDiag& d, bool failed, double totalMs)
{
    if (!failed && totalMs < 100.0) return;
    std::string steps;
    for (size_t i = 0; i < kStepCount; ++i)
        if (d.steps[i]) steps += std::string(steps.empty() ? "" : ", ") + kFreezeStepNames[i] + " x" + std::to_string(d.steps[i]);
    CU_LOGW("code freeze: %s after %u attempt(s) in %.1f ms, %zu threads; given up at: %s; slowest call %.1f ms (%s, thread %lu)",
            failed ? "failed" : "done", d.attempts, totalMs, d.threads, steps.empty() ? "-" : steps.c_str(),
            d.slowMs, kFreezeStepNames[d.slowStep], d.slowTid);
    for (size_t i = 0; i < d.nRows; ++i) {
        const auto& r = d.rows[i];
        CU_LOGW("code freeze: thread %lu, %s x%u, code 0x%lx%s%s: %s", r.tid, kFreezeStepNames[r.step], r.hits, r.code,
                r.at ? ", at " : "", r.at ? moduleOffset(r.at).c_str() : "", r.tid ? describeThread(r.tid).c_str() : "-");
    }
    if (d.slowMs >= 100.0 && d.slowTid) CU_LOGW("code freeze: slow thread %lu: %s", d.slowTid, describeThread(d.slowTid).c_str());
}

// Atomically writes `items[0..count-1]` iff EVERY site's current bytes equal its `expected`
// bytes, inside ONE lock-free NtGetNextThread fixpoint thread freeze. Verifies every live
// thread's RIP is outside [item.addr-15, item.addr+item.size) and stack has no return address
// inside (item.addr, item.addr+item.size) for ALL items in the batch. Zero heap allocations or
// logging while any thread is suspended; SEH guarantees all suspended threads are resumed.
// `outNotFrozen` (optional): set when it failed because the threads could not all be stopped, whatever the items are.
int writeCodeBatchFrozen(const FrozenWriteItem* items, size_t count, bool* outNotFrozen = nullptr)
{
    if (outNotFrozen) *outNotFrozen = false;
    if (!items || count == 0 || count > kMaxBatchSize) return CU_PATCH_ERR_INVALID;

    const NtApi& nt = ntApi();
    if (!nt.getNextThread || !nt.queryThread) return CU_PATCH_ERR_FAILED;

    constexpr int kMaxAttempts = 16;
    constexpr int kMaxFixpointRounds = 6;
    // How long one freeze waits, over all its attempts, for threads that are ending. Raised, such a thread needs one turn
    // on the CPU (measured: under 1 ms on full cores). 100 ms is three full time slices, for a machine where even that
    // turn has to wait; a thread that is not gone by then hangs in a driver, and waiting longer does not help.
    constexpr double kMaxEndingWaitMs = 100.0;
    constexpr ACCESS_MASK kThreadAccess =
        THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION;

    const HANDLE selfProc = GetCurrentProcess();
    const DWORD selfTid = GetCurrentThreadId();
    bool anyMultiByte = false;
    for (size_t i = 0; i < count; ++i) {
        if (items[i].size > 1) { anyMultiByte = true; break; }
    }

    struct SuspendedThread { DWORD tid; HANDLE handle; };
    std::vector<SuspendedThread> suspended;
    suspended.reserve(1024);
    FreezeDiag diag;
    LARGE_INTEGER t0{}, tCall{};
    QueryPerformanceCounter(&t0);

    double endingWaitMs = 0;
    bool stopped = false;              // the last attempt had every thread suspended
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        suspended.clear();
        HANDLE ending = nullptr;
        bool busy = false;
        bool needGrow = false;
        ++diag.attempts;

        // Fixpoint freeze: keep enumerating via NtGetNextThread (pure syscall, no user locks)
        // until a full pass discovers zero new live threads.
        bool fixpoint = false;
        for (int round = 0; round < kMaxFixpointRounds; ++round) {
            bool foundNew = false;
            HANDLE prev = nullptr;
            bool prevOwned = false;
            bool enumFailed = false;

            for (;;) {
                HANDLE next = nullptr;
                LONG st = nt.getNextThread(selfProc, prev, kThreadAccess, 0, 0, &next);
                if (prevOwned && prev) CloseHandle(prev);
                prev = nullptr;
                prevOwned = false;

                if (st == kStatusNoMoreEntries) break;
                if (st < 0 || !next) { diag.fail(kStepEnum, 0, (DWORD)st); enumFailed = true; break; }

                DWORD tid = GetThreadId(next);
                if (tid == 0 || tid == selfTid) {
                    prev = next;
                    prevOwned = true;
                    continue;
                }
                bool already = false;
                for (const auto& s : suspended) {
                    if (s.tid == tid) { already = true; break; }
                }
                if (already) {
                    prev = next;
                    prevOwned = true;
                    continue;
                }
                if (suspended.size() >= suspended.capacity()) {
                    diag.fail(kStepGrow, 0, 0);
                    needGrow = true;
                    prev = next;
                    prevOwned = true;
                    break;
                }
                QueryPerformanceCounter(&tCall);
                const DWORD prevCount = SuspendThread(next);
                const DWORD suspendErr = prevCount == (DWORD)-1 ? GetLastError() : 0;
                diag.timed(kStepSuspend, tid, msSince(tCall));
                if (prevCount == (DWORD)-1) {
                    if (!isThreadExited(next)) {
                        diag.fail(kStepSuspend, tid, suspendErr);
                        enumFailed = true;
                        ending = openEndingThread(next);
                    }
                    prev = next;
                    prevOwned = true;
                    if (enumFailed) break;
                    continue;
                }
                suspended.push_back({ tid, next });   // capacity checked above: never allocates
                foundNew = true;
                prev = next;
                prevOwned = false;                    // handle now owned by `suspended`
            }
            if (prevOwned && prev) CloseHandle(prev);

            if (needGrow || enumFailed) { busy = true; break; }
            if (!foundNew) { fixpoint = true; break; }
        }
        if (!fixpoint && !busy) { diag.fail(kStepRounds, 0, 0); busy = true; }
        diag.threads = suspended.size();
        stopped = !busy;

        // Verify every suspended thread is actually parked (GetThreadContext acts as a
        // kernel barrier for SuspendThread) and has neither RIP nor a stack return address
        // in any protected window in the batch.
        if (!busy) {
            for (const auto& s : suspended) {
                CONTEXT ctx{};
                ctx.ContextFlags = CONTEXT_CONTROL;
                QueryPerformanceCounter(&tCall);
                const BOOL gotContext = cuGetSuspendedContext(s.handle, &ctx);
                const DWORD contextErr = gotContext ? 0 : GetLastError();
                diag.timed(kStepContext, s.tid, msSince(tCall));
                if (!gotContext) {
                    if (isThreadExited(s.handle)) continue;
                    diag.fail(kStepContext, s.tid, contextErr);
                    ending = openEndingThread(s.handle);   // ended by another program after we suspended it
                    busy = true;
                    break;
                }
                for (size_t i = 0; i < count; ++i) {
                    uintptr_t guardLo = items[i].addr > 15 ? items[i].addr - 15 : 0;
                    uintptr_t guardHi = items[i].addr + items[i].size;
                    if (ctx.Rip >= guardLo && ctx.Rip < guardHi) {
                        diag.fail(kStepRip, s.tid, 0, ctx.Rip);
                        busy = true;
                        break;
                    }
                }
                if (busy) break;

                if (anyMultiByte) {
                    ThreadBasicInfo tbi{};
                    LONG qst = nt.queryThread(s.handle, kThreadBasicInformation, &tbi, sizeof tbi, nullptr);
                    if (qst < 0) {
                        if (isThreadExited(s.handle)) continue;
                        diag.fail(kStepTeb, s.tid, (DWORD)qst);
                        busy = true;
                        break;
                    }
                    bool stackHit = false;
                    if (!stackHitsAnyRangeGuarded(tbi.tebBase, ctx.Rsp, items, count, &stackHit) || stackHit) {
                        diag.fail(stackHit ? kStepReturn : kStepStack, s.tid, 0, ctx.Rip);
                        busy = true;
                        break;
                    }
                }
            }
        }

        int rc = CU_PATCH_ERR_FAILED;
        if (!busy) {
            rc = applyFrozenBatchGuarded(items, count, nt.pageSize);
        }

        for (const auto& s : suspended) {
            ResumeThread(s.handle);
            CloseHandle(s.handle);
        }
        suspended.clear();

        if (!busy) {
            logFreezeDiag(diag, rc != CU_PATCH_OK, msSince(t0));
            return rc;
        }
        if (needGrow) suspended.reserve(suspended.capacity() * 2);
        else if (ending && endingWaitMs < kMaxEndingWaitMs) {
            QueryPerformanceCounter(&tCall);
            WaitForSingleObject(ending, (DWORD)(kMaxEndingWaitMs - endingWaitMs) + 1);
            endingWaitMs += msSince(tCall);
        } else Sleep(1);
        if (ending) CloseHandle(ending);
    }
    if (outNotFrozen) *outNotFrozen = !stopped;
    logFreezeDiag(diag, true, msSince(t0));
    return CU_PATCH_ERR_FAILED;
}

int writeCodeFrozen(uintptr_t addr, const uint8_t* expected, const uint8_t* replacement, size_t size)
{
    FrozenWriteItem item{ addr, expected, replacement, size };
    return writeCodeBatchFrozen(&item, 1);
}

std::string formatTarget(uintptr_t addr, const Image& img, const char* label)
{
    char buf[96];
    if (addr >= img.base && addr < img.base + img.size)
        snprintf(buf, sizeof buf, "rva %llx", (unsigned long long)(addr - img.base));
    else
        snprintf(buf, sizeof buf, "%p", (void*)addr);
    if (label && *label) return std::string(label) + " (" + buf + ")";
    return buf;
}

} // namespace

static Image g_img;
static const RttiIndex& rttiIndex();
static bool g_mhInit = false;
static bool g_down = false;      // set by shutdown(): MinHook stays initialised, but no new hook or code patch is accepted
static std::vector<std::pair<uintptr_t, uintptr_t>> g_code;   // every executable section

const Image& host() { return g_img; }

bool isCodeAddr(uintptr_t a)
{
    for (auto& r : g_code) if (a >= r.first && a < r.second) return true;
    return false;
}

static std::string fileVersion(const std::wstring& path)
{
    DWORD h = 0, n = GetFileVersionInfoSizeW(path.c_str(), &h);
    if (!n) return {};
    std::vector<uint8_t> buf(n);
    if (!GetFileVersionInfoW(path.c_str(), 0, n, buf.data())) return {};
    VS_FIXEDFILEINFO* fi = nullptr; UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", (void**)&fi, &len) || !fi) return {};
    char s[64];
    snprintf(s, sizeof s, "%u.%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS),
             HIWORD(fi->dwFileVersionLS), LOWORD(fi->dwFileVersionLS));
    return s;
}

bool init()
{
    HMODULE exe = GetModuleHandleW(nullptr);
    MODULEINFO mi{};
    GetModuleInformation(GetCurrentProcess(), exe, &mi, sizeof mi);
    g_img.base = (uintptr_t)exe;
    g_img.size = mi.SizeOfImage;
    wchar_t p[MAX_PATH]; GetModuleFileNameW(exe, p, MAX_PATH);
    g_img.path = p;
    g_img.version = fileVersion(p);

    auto dos = (IMAGE_DOS_HEADER*)exe;
    auto nt = (IMAGE_NT_HEADERS64*)(g_img.base + dos->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        char name[9]{}; memcpy(name, sec->Name, 8);
        uintptr_t b = g_img.base + sec->VirtualAddress, e = b + sec->Misc.VirtualSize;
        if (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) g_code.push_back({ b, e });   // .text, IPPCODE, ...
        if (!strcmp(name, ".text"))  { g_img.textBegin = b;  g_img.textEnd = e; }
        if (!strcmp(name, ".rdata")) { g_img.rdataBegin = b; g_img.rdataEnd = e; }
    }
    CU_LOGI("host %s version %s base=%p size=%zx", narrow(g_img.path).c_str(), g_img.version.c_str(),
            (void*)g_img.base, g_img.size);
    if (HANDLE t = CreateThread(nullptr, 0, [](void*) -> DWORD { rttiIndex(); return 0; }, nullptr, 0, nullptr)) CloseHandle(t);

    if (MH_Initialize() != MH_OK) { CU_LOGE("MH_Initialize failed"); return false; }
    g_mhInit = true;
    g_down = false;
    return true;
}

namespace {

// Plain SEH helpers (no C++ destructors): the variable lives in a mod's data section.
bool loadPtrGuarded(void* const* var, void** out)
{
    __try { *out = *(void* const volatile*)var; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool storePtrGuarded(void** var, void* value)
{
    __try { InterlockedExchangePointer(var, value); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Chained hooks on one function (mods' and core services', installCoreBatch) form a chain in install order, innermost
// first: hook k sits on the detour of hook k-1, so disabling hook k-1 also cuts off every later hook. At exit only kept
// hooks (a mod's keepHooksOnExit, a core service's keepOnExit) may keep working, wherever they sit in the chain:
//   - hooks after the last kept one are disabled (restoring the outermost prologue never cuts an inner hook);
//   - hooks before it that are not kept stay linked, but are skipped: each kept hook's `original` variable
//     is pointed at the trampoline that enters the next kept hook below it (or the function itself), so the
//     skipped hooks' code is never entered again.
// A kept hook registered without an `original` variable never calls down, so it needs no redirect.
// Sets linked[i] for every non-kept hook that must stay enabled; returns how many are skipped, and in `running`
// how many could not be skipped (the chain cannot be relinked) and keep running.
size_t relinkKeptChains(std::vector<char>& linked, size_t& running)
{
    linked.assign(g_hookRanges.size(), 0);
    std::map<uintptr_t, std::vector<size_t>> chains;
    for (size_t i = 0; i < g_hookRanges.size(); ++i) {
        if (g_hookRanges[i].chained && g_hookRanges[i].origTarget) chains[g_hookRanges[i].origTarget].push_back(i);
    }
    size_t skipped = 0;
    running = 0;
    for (auto& [fn, ch] : chains) {
        size_t last = ch.size();
        for (size_t p = 0; p < ch.size(); ++p) if (g_hookRanges[ch[p]].keepOnExit) last = p;
        if (last == ch.size() || last == 0) continue;   // nothing kept, or the kept hook is innermost: nothing sits below it

        struct Step { size_t idx; void* to; };
        std::vector<Step> steps;
        bool ok = true;
        size_t prevKept = ch.size();                    // chain position of the previous kept hook, none yet
        for (size_t p = 0; p <= last && ok; ++p) {
            const HookRange& h = g_hookRanges[ch[p]];
            if (!h.keepOnExit) continue;
            // Hook p's trampoline enters the code it was installed on. The kept hook below must be entered through
            // the trampoline of the hook right above it (that one runs its detour body); no kept hook below: the function.
            size_t want = prevKept == ch.size() ? 0 : prevKept + 1;
            if (want != p && h.origVar) {               // no original variable: the hook never calls down, nothing to redirect
                void* cur = nullptr;
                ok = h.tramp && g_hookRanges[ch[want]].tramp &&
                     loadPtrGuarded(h.origVar, &cur) && cur == h.tramp;
                if (ok) steps.push_back({ ch[p], g_hookRanges[ch[want]].tramp });
            }
            prevKept = p;
        }
        if (ok) {
            for (const auto& st : steps) {
                if (!storePtrGuarded(g_hookRanges[st.idx].origVar, st.to)) { ok = false; break; }
            }
        }
        if (!ok) {
            CU_LOGW("hooks: chain on rva %llx cannot be relinked at exit; its non-kept hooks below the last kept one stay enabled",
                    (unsigned long long)(fn - g_img.base));
        }
        for (size_t p = 0; p < last; ++p) {
            if (g_hookRanges[ch[p]].keepOnExit) continue;
            linked[ch[p]] = 1;
            if (!ok) { ++running; continue; }
            ++skipped;
            CU_LOGI("hooks: '%s' stays linked below kept hook(s) on rva %llx but is skipped at exit",
                            g_hookRanges[ch[p]].what.c_str(), (unsigned long long)(fn - g_img.base));
        }
    }
    return skipped;
}

// Takes a hook that is not enabled off its chain. Later hooks of the chain first: they were created on its detour.
void unchainLocked(HookRange& h)
{
    if (!h.chained) return;
    if (h.target == h.origTarget) g_outermost.erase(h.origTarget);
    else g_outermost[h.origTarget] = h.target;
    h.chained = false;
    h.keepOnExit = false;
}

// The hooks of start `s` still waiting are never enabled. They stay created, so that `original` works until the start
// returns (endModStart removes them).
void failStartLocked(ModStart& s, const std::string& why)
{
    s.failed = why;
    for (size_t i = g_hookRanges.size(); i-- > 0;) if (g_hookRanges[i].start == s.id) unchainLocked(g_hookRanges[i]);
}

// Enables the hooks that wait in the innermost start, in one MinHook freeze, all or nothing (caller holds g_patchMx with
// the watchdog paused). True when none is left waiting.
bool enableWaitingLocked()
{
    if (g_starts.empty()) return true;
    ModStart& s = g_starts.back();
    if (!s.failed.empty()) return false;
    LARGE_INTEGER freq{}, t0{}, t1{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    size_t n = 0;
    MH_STATUS st = MH_OK;
    for (const auto& h : g_hookRanges) {
        if (h.start != s.id) continue;
        ++n;
        if (st == MH_OK) st = MH_QueueEnableHook((void*)h.target);
    }
    if (!n) return true;
    if (st == MH_OK) st = MH_ApplyQueued();
    if (st != MH_OK) {
        for (const auto& h : g_hookRanges) if (h.start == s.id) MH_QueueDisableHook((void*)h.target);
        MH_ApplyQueued();                              // freezes only when the failed apply had enabled some
        failStartLocked(s, std::string("its hooks could not be enabled (") + MH_StatusToString(st) + ")");
        CU_LOGE("hooks: %zu hook(s) of '%s' not enabled: %s", n, s.owner.c_str(), MH_StatusToString(st));
        return false;
    }
    QueryPerformanceCounter(&t1);
    for (auto& h : g_hookRanges) if (h.start == s.id) h.start = 0;
    g_waiting.fetch_sub(n, std::memory_order_release);
    CU_LOGI("hooks: enabled %zu hook(s) of '%s' in one freeze (%.1f ms)", n, s.owner.c_str(),
            1000.0 * (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart);
    return true;
}

// Whether the bytes MinHook will write for `h` can be made writable (EnableHookLL in hook.c, the same calls): the one
// reason of the hook's own for which an enable can fail.
bool canBePatched(const HookRange& h)
{
    const bool above = h.begin < h.target;             // hot patch area: a jump before the target, a short jump at it
    void* at = (void*)(above ? h.target - 5 : h.target);
    const size_t size = above ? 7 : 5;
    DWORD prot = 0;
    if (!VirtualProtect(at, size, PAGE_EXECUTE_READWRITE, &prot)) return false;
    VirtualProtect(at, size, prot, &prot);
    return true;
}

} // namespace

void shutdown()
{
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    g_down = true;
    for (auto& s : g_starts) if (s.failed.empty()) failStartLocked(s, "its hooks could not be enabled (Cubays is shut down)");
    if (g_mhInit) {
        // CubaysCoreStop runs inside PSequencerApplication::~PSequencerApplication (0x1D34B6A)
        // BEFORE Cubase tears down Lego::Context (0x1D34BE6), PBaiosManager (0x1D34BF4) and
        // AudioEngine::MultithreadingSetupManager (0x1D34C01, audio/prefetch threads).
        // Disable every hook that is not kept: core hooks, core service hooks installed without keepOnExit, and
        // every mod hook whose manifest did not opt into "keepHooksOnExit": true. Keep the kept ones enabled so
        // code that maintains modified data-structure invariants (e.g. Currentern's chunked StepSelection keys)
        // stays safe until OS exit, and never call MH_Uninitialize() so trampolines stay
        // mapped while Cubase's remaining threads finish tearing down.
        // A non-kept hook below a kept one on the same function is not disabled (that would unlink the kept
        // hook with it): relinkKeptChains() makes the kept hooks skip it instead.
        std::vector<char> linked;
        size_t modRunning = 0;
        size_t modSkipped = relinkKeptChains(linked, modRunning);
        size_t coreDisabled = 0, modDisabled = 0, modKept = 0, coreKept = 0;
        for (size_t i = 0; i < g_hookRanges.size(); ++i) {
            const auto& h = g_hookRanges[i];
            if (h.keepOnExit) {
                if (h.isMod) ++modKept;
                else ++coreKept;
                continue;
            }
            if (linked[i]) continue;
            if (MH_QueueDisableHook((void*)h.target) == MH_OK) {
                if (h.isMod) ++modDisabled;
                else ++coreDisabled;
            }
        }
        if (coreDisabled + modDisabled > 0) MH_ApplyQueued();
        CU_LOGI("hooks: disabled %zu hook(s) (%zu core, %zu mod); kept %zu opt-in mod hook(s) and %zu core service hook(s); skipped %zu non-kept hook(s) below kept ones; left running %zu non-kept hook(s) below kept ones (chain not relinkable); trampolines left mapped",
                coreDisabled + modDisabled, coreDisabled, modDisabled, modKept, coreKept, modSkipped, modRunning);
    }
}

sym::logic::Found scan(const char* sig, bool wholeImage)
{
    const uintptr_t b = wholeImage ? g_img.base : g_img.textBegin;
    const uintptr_t e = wholeImage ? g_img.base + g_img.size : g_img.textEnd;
    return sym::logic::findOne((const uint8_t*)b, (const uint8_t*)e, sig);
}

uintptr_t scanUnique(const char* sig, const char* what)
{
    auto r = scan(sig);
    if (r.count != 1) {
        CU_LOGE("signature '%s' matched %zu times (need 1)", what, r.count);
        return 0;
    }
    CU_LOGD("signature '%s' -> rva %llx", what, (unsigned long long)((uintptr_t)r.first - g_img.base));
    return (uintptr_t)r.first;
}

uintptr_t rel32(uintptr_t insn, int opOffset, int insnLen)
{
    int32_t d; memcpy(&d, (void*)(insn + opOffset), 4);
    return insn + insnLen + d;
}

// Made once, in 25 to 300 ms: init() has a thread of its own begin with it, and whoever asks before it is ready, on any thread,
// waits here (or makes it, when he is the first). Only read afterwards.
static const RttiIndex& rttiIndex()
{
    static const RttiIndex index = [] {
        const ULONGLONG begin = GetTickCount64();
        RttiIndex made({ reinterpret_cast<const uint8_t*>(g_img.base), g_img.base, g_img.size,
                         g_img.rdataBegin - g_img.base, g_img.rdataEnd - g_img.base });
        CU_LOGI("vtable index: %zu vtables in %llu ms", made.all().size(), GetTickCount64() - begin);
        return made;
    }();
    return index;
}

uintptr_t vtableOf(const char* rttiName, uint32_t colOffset)
{
    const uint32_t rva = rttiIndex().vtable(rttiName, colOffset);
    return rva ? g_img.base + rva : 0;
}

std::vector<uintptr_t> vtablesOf(const std::vector<std::pair<std::string, uint32_t>>& specs)
{
    std::vector<uintptr_t> out;
    out.reserve(specs.size());
    for (const auto& [name, offset] : specs) out.push_back(vtableOf(name.c_str(), offset));
    return out;
}

std::vector<uintptr_t> vtablesOf(const std::vector<std::string>& names)
{
    std::vector<std::pair<std::string, uint32_t>> specs;
    specs.reserve(names.size());
    for (const auto& n : names) specs.emplace_back(n, 0u);
    return vtablesOf(specs);
}

size_t vtableSlots(uintptr_t vt)
{
    size_t n = 0;
    while (n < 1024) {
        if (!isCodeAddr(*(const uintptr_t*)(vt + 8 * n))) break;
        ++n;
    }
    return n;
}

// Plain-C reader: no C++ objects, so __try is allowed here.
bool safeCopy(const void* src, void* dst, size_t n)
{
    __try { memcpy(dst, src, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

std::string rttiNameOf(const void* obj)
{
    uintptr_t vt = 0, col = 0;
    if (!obj || !safeCopy(obj, &vt, sizeof vt) || !vt) return {};
    if (!safeCopy((const void*)(vt - 8), &col, sizeof col) || col < g_img.base || col >= g_img.base + g_img.size)
        return {};
    uint32_t c[6];
    if (!safeCopy((const void*)col, c, sizeof c) || c[0] != 1 || c[3] >= g_img.size) return {};
    char name[160]{};
    if (!safeCopy((const void*)(g_img.base + c[3] + 16), name, sizeof name - 1)) return {};
    return name[0] == '.' ? std::string(name) : std::string();
}

namespace {

bool installLocked(uintptr_t target, uintptr_t origTarget, void* detour, void** orig,
                   const char* what, const char* owner, bool isMod, bool keepOnExit, size_t* outRangeIdx,
                   bool chained = true)
{
    if (g_down) { CU_LOGE("hook %s refused: core is shut down", what); return false; }
    if (!target) { CU_LOGE("hook %s: no target", what); return false; }
    uintptr_t hBegin = target, hEnd = target + 5;
    computeHookRange(target, hBegin, hEnd);
    for (const auto& p : g_patches) {
        if (rangesOverlap(hBegin, hEnd, p.target, p.target + p.size)) {
            CU_LOGE("hook %s @ %s refused: overlaps active code patch #%d by %s",
                    what, formatTarget(target, g_img, nullptr).c_str(), p.handle, p.owner.c_str());
            return false;
        }
    }
    MH_STATUS s = MH_CreateHook((void*)target, detour, orig);
    if (s != MH_OK) { CU_LOGE("hook %s: MH_CreateHook %s", what, MH_StatusToString(s)); return false; }
    if (outRangeIdx) *outRangeIdx = g_hookRanges.size();
    g_hookRanges.push_back({ hBegin, hEnd, target, origTarget, what ? what : "", owner ? owner : "", isMod, keepOnExit,
                             chained, orig, orig ? *orig : nullptr });
    CU_LOGI("hook %s @ rva %llx", what, (unsigned long long)(target - g_img.base));
    return true;
}

} // namespace

bool install(uintptr_t target, void* detour, void** orig, const char* what)
{
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    enableWaitingLocked();
    if (!installLocked(target, target, detour, orig, what, nullptr, false, false, nullptr, false)) return false;
    g_coreHooks.push_back({ target, false, false });
    return true;
}

size_t coreHookMark()
{
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    return g_coreHooks.size();
}

void holdCoreHooksFrom(size_t mark)
{
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    for (size_t i = mark; i < g_coreHooks.size(); ++i) g_coreHooks[i].held = true;
}

bool enableNow(uintptr_t target)
{
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    enableWaitingLocked();
    MH_STATUS s = MH_EnableHook((void*)target);
    if (s != MH_OK && s != MH_ERROR_ENABLED) { CU_LOGE("MH_EnableHook(rva %llx): %s",
        (unsigned long long)(target - g_img.base), MH_StatusToString(s)); return false; }
    for (auto& h : g_coreHooks) if (h.target == target) h.enabled = true;
    return true;
}

bool coreHookEnabled(uintptr_t target)
{
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    return !g_down && std::any_of(g_coreHooks.begin(), g_coreHooks.end(),
                                  [&](const CoreHook& h) { return h.target == target && h.enabled; });
}

bool enableAll()
{
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    enableWaitingLocked();
    size_t held = 0;
    for (auto& h : g_coreHooks) held += h.held;
    if (!held && !g_waiting) {                         // a failed start's hooks are created too: MH_ALL_HOOKS would enable them
        MH_STATUS s = MH_EnableHook(MH_ALL_HOOKS);
        if (s != MH_OK) { CU_LOGE("MH_EnableHook: %s", MH_StatusToString(s)); return false; }
        for (auto& h : g_coreHooks) h.enabled = true;
        return true;
    }
    // Some held: the others one by one, in one freeze (mod hooks are never enabled here).
    std::vector<CoreHook*> queued;
    for (auto& h : g_coreHooks) if (!h.held && MH_QueueEnableHook((void*)h.target) == MH_OK) queued.push_back(&h);
    MH_STATUS s = held < g_coreHooks.size() ? MH_ApplyQueued() : MH_OK;
    if (held) CU_LOGW("hooks: %zu core hook(s) held disabled (their lateStart step faulted)", held);
    if (s != MH_OK) { CU_LOGE("MH_ApplyQueued: %s", MH_StatusToString(s)); return false; }
    for (CoreHook* h : queued) h->enabled = true;
    return true;
}

bool hookChained(uintptr_t target, void* detour, void** orig,
                 const char* what, const char* owner, bool keepOnExit)
{
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    // During its owner's start, on the thread that runs it, the hook waits for the start's one freeze. Any other hook may
    // be created on the detour of a waiting one: those are enabled first.
    const ModStart* start = g_starts.empty() ? nullptr : &g_starts.back();
    if (start && (!owner || start->owner != owner || start->thread != GetCurrentThreadId())) start = nullptr;
    if (!start) enableWaitingLocked();
    else if (!start->failed.empty()) {
        CU_LOGE("hook %s refused: the start of '%s' has failed, %s", what, owner, start->failed.c_str());
        return false;
    }
    uintptr_t at = target;
    auto it = g_outermost.find(target);
    if (it != g_outermost.end()) at = it->second;
    size_t rangeIdx = 0;
    if (!installLocked(at, target, detour, orig, what, owner, true, keepOnExit, &rangeIdx)) return false;
    MH_STATUS s = !start ? MH_EnableHook((void*)at) : canBePatched(g_hookRanges[rangeIdx]) ? MH_OK : MH_ERROR_MEMORY_PROTECT;
    if (s != MH_OK) {
        CU_LOGE("hook %s: enable %s", what, MH_StatusToString(s));
        MH_RemoveHook((void*)at);
        if (rangeIdx < g_hookRanges.size() && g_hookRanges[rangeIdx].target == at)
            g_hookRanges.erase(g_hookRanges.begin() + rangeIdx);
        return false;
    }
    g_outermost[target] = (uintptr_t)detour;
    if (start) {
        g_hookRanges[rangeIdx].start = start->id;
        g_waiting.fetch_add(1, std::memory_order_release);
    }
    return true;
}

void beginModStart(const std::string& owner)
{
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    enableWaitingLocked();                             // of a start this one runs inside
    g_starts.push_back({ g_nextStart++, owner, GetCurrentThreadId(), {} });
}

bool enableStartHooks(const std::string& owner)
{
    if (!g_waiting.load(std::memory_order_acquire)) return true;
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    for (size_t i = g_starts.size(); i-- > 0;) {
        if (g_starts[i].owner != owner) continue;
        return i + 1 == g_starts.size() ? enableWaitingLocked() : g_starts[i].failed.empty();
    }
    return true;
}

bool endModStart(bool ok, std::string& why)
{
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    if (g_starts.empty()) return true;
    if (ok) enableWaitingLocked();
    ModStart s = std::move(g_starts.back());
    g_starts.pop_back();
    size_t removed = 0;
    for (size_t i = g_hookRanges.size(); i-- > 0;) {   // last first: a later hook may sit on the detour of an earlier one
        HookRange& h = g_hookRanges[i];
        if (h.start != s.id) continue;
        unchainLocked(h);
        h.start = 0;
        g_waiting.fetch_sub(1, std::memory_order_release);
        MH_STATUS rs = MH_RemoveHook((void*)h.target);
        if (rs != MH_OK) {
            // it may be enabled after all: its range and its `original` stay, shutdown disables it
            CU_LOGE("hook %s: MH_RemoveHook %s; hook and range kept", h.what.c_str(), MH_StatusToString(rs));
            continue;
        }
        void* cur = nullptr;                           // the variable may be gone and its memory used for something else
        if (h.origVar && loadPtrGuarded(h.origVar, &cur) && cur == h.tramp) storePtrGuarded(h.origVar, nullptr);
        g_hookRanges.erase(g_hookRanges.begin() + i);
        ++removed;
    }
    if (removed) CU_LOGI("hooks: removed %zu hook(s) of '%s' that were not enabled (its start failed)", removed, s.owner.c_str());
    if (s.failed.empty()) return true;
    why = s.failed;
    return false;
}

// Several chained hooks, enabled together. MH_ApplyQueued acts on every hook that is queued at that moment, so the queueing and the apply
// must both stay inside g_patchMx (with the watchdog paused): a hook queued by another caller outside the lock would be enabled by this apply.
namespace {

// The batch body of hookChainedBatch / installCoreBatch (caller holds g_patchMx with the watchdog paused).
bool chainedBatchLocked(const HookSpec* specs, size_t count, const char* owner, bool isMod, bool keepOnExit)
{
    std::vector<uintptr_t> at(count, 0);
    size_t made = 0;
    bool ok = true;
    for (; made < count; ++made) {
        const HookSpec& sp = specs[made];
        uintptr_t a = sp.target;
        auto it = g_outermost.find(sp.target);
        if (it != g_outermost.end()) a = it->second;
        size_t rangeIdx = 0;
        if (!installLocked(a, sp.target, sp.detour, sp.orig, sp.what, owner, isMod, keepOnExit, &rangeIdx)) { ok = false; break; }
        at[made] = a;
        if (MH_QueueEnableHook((void*)a) != MH_OK) { ++made; ok = false; break; }
    }
    if (ok) {
        MH_STATUS s = MH_ApplyQueued();            // one MinHook freeze for the whole batch, under the same lock and watchdog pause as hookChained
        if (s != MH_OK) { CU_LOGE("hook batch '%s': enable %s", owner ? owner : "", MH_StatusToString(s)); ok = false; }
    }
    if (!ok) {
        // all or nothing: take every hook of this batch out again, so no created-but-unused hook is left to be enabled later by enableAll()
        for (size_t k = 0; k < made; ++k) {
            if (!at[k]) continue;
            // MH_RemoveHook alone: it disables an enabled hook itself, with the freeze that also moves thread IPs out of the patch
            // (a prior MH_DisableHook freezes with ACTION_ENABLE and does not), and then frees the trampoline.
            MH_STATUS rs = MH_RemoveHook((void*)at[k]);
            if (rs != MH_OK) {
                // the hook may still be installed: keep its range (the keep-at-exit bookkeeping and shutdown still see it) and its *orig
                CU_LOGE("hook batch '%s': rollback of %s: MH_RemoveHook %s; hook and range kept", owner ? owner : "", specs[k].what ? specs[k].what : "?", MH_StatusToString(rs));
                continue;
            }
            if (specs[k].orig) *specs[k].orig = nullptr;
            g_hookRanges.erase(std::remove_if(g_hookRanges.begin(), g_hookRanges.end(),
                                              [&](const HookRange& h) { return h.target == at[k]; }), g_hookRanges.end());
        }
        return false;
    }
    for (size_t k = 0; k < count; ++k) g_outermost[specs[k].target] = (uintptr_t)specs[k].detour;
    return true;
}

} // namespace

bool hookChainedBatch(const HookSpec* specs, size_t count, const char* owner, bool keepOnExit)
{
    if (!specs || count == 0) return false;
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    enableWaitingLocked();
    return chainedBatchLocked(specs, count, owner, true, keepOnExit);
}

bool installCoreBatch(const HookSpec* specs, size_t count, const char* serviceName, bool keepOnExit)
{
    if (!specs || count == 0) return false;
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    enableWaitingLocked();
    std::string owner = std::string("service:") + (serviceName ? serviceName : "?");
    bool ok = chainedBatchLocked(specs, count, owner.c_str(), false, keepOnExit);
    CU_LOGI("hooks: %s %zu hook(s) for %s%s", ok ? "installed and enabled" : "rolled back", count, owner.c_str(),
            ok && keepOnExit ? " (kept at exit)" : "");
    return ok;
}

void clearKeepOnExit(const std::string& owner)
{
    if (owner.empty()) return;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    for (auto& h : g_hookRanges) {
        if (h.isMod && h.owner == owner) h.keepOnExit = false;
    }
}

int patchCode(uintptr_t target, const void* expected, const void* replacement, size_t size,
              const std::string& owner, const char* label)
{
    if (!target || !expected || !replacement || size == 0 || size > kMaxPatchSize) {
        CU_LOGE("[%s] patchCode refused: invalid arguments (target=%p size=%zu)", owner.c_str(), (void*)target, size);
        return CU_PATCH_ERR_INVALID;
    }
    if (!isExecutableRange(target, size)) {
        CU_LOGE("[%s] patchCode %s refused: target is not committed executable code",
                owner.c_str(), formatTarget(target, g_img, label).c_str());
        return CU_PATCH_ERR_INVALID;
    }

    const auto* exp = static_cast<const uint8_t*>(expected);
    const auto* rep = static_cast<const uint8_t*>(replacement);
    std::string desc = formatTarget(target, g_img, label);

    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);

    if (g_down) {
        CU_LOGE("[%s] patchCode %s refused: core is shut down", owner.c_str(), desc.c_str());
        return CU_PATCH_ERR_FAILED;
    }

    for (const auto& h : g_hookRanges) {
        if (rangesOverlap(target, target + size, h.begin, h.end)) {
            CU_LOGE("[%s] patchCode %s [%zu B] refused: overlaps hook '%s'",
                    owner.c_str(), desc.c_str(), size, h.what.c_str());
            return CU_PATCH_ERR_HOOKED;
        }
    }
    for (const auto& p : g_patches) {
        if (rangesOverlap(target, target + size, p.target, p.target + p.size)) {
            CU_LOGE("[%s] patchCode %s [%zu B] refused: overlaps patch #%d by '%s'",
                    owner.c_str(), desc.c_str(), size, p.handle, p.owner.c_str());
            return CU_PATCH_ERR_OVERLAP;
        }
    }

    // Fast pre-check before suspending threads when pages are directly readable
    // (execute-only PAGE_EXECUTE pages are verified inside writeCodeFrozen after VirtualProtect).
    uint8_t cur[kMaxPatchSize]{};
    if (safeCopy((const void*)target, cur, size)) {
        if (memcmp(cur, exp, size) != 0) {
            CU_LOGE("[%s] patchCode %s refused: byte mismatch (expected [%s], actual [%s])",
                    owner.c_str(), desc.c_str(), hexBytes(exp, size).c_str(), hexBytes(cur, size).c_str());
            return CU_PATCH_ERR_MISMATCH;
        }
    }

    enableWaitingLocked();                             // the patched code may need a hook that waits
    int rc = writeCodeFrozen(target, exp, rep, size);
    if (rc != CU_PATCH_OK) {
        CU_LOGE("[%s] patchCode %s failed (%d)", owner.c_str(), desc.c_str(), rc);
        return rc;
    }

    PatchRecord rec;
    rec.handle = g_nextPatchHandle++;
    rec.target = target;
    rec.size = size;
    rec.owner = owner;
    rec.label = label ? label : "";
    memcpy(rec.original.data(), exp, size);
    memcpy(rec.replacement.data(), rep, size);
    g_patches.push_back(rec);
    CU_LOGI("[%s] patch #%d applied @ %s (%zu B: [%s] -> [%s])",
            owner.c_str(), rec.handle, desc.c_str(), size,
            hexBytes(exp, size).c_str(), hexBytes(rep, size).c_str());
    return rec.handle;
}

int repatchCodeBatch(const CuRepatchItem* items, size_t count, const std::string& owner)
{
    if (!items || count == 0 || count > kMaxBatchSize) {
        CU_LOGE("[%s] repatchCodeBatch refused: invalid arguments (items=%p count=%zu)",
                owner.c_str(), (const void*)items, count);
        return CU_PATCH_ERR_INVALID;
    }

    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);

    size_t recIdx[kMaxBatchSize]{};
    FrozenWriteItem batch[kMaxBatchSize]{};

    for (size_t i = 0; i < count; ++i) {
        if (items[i].handle <= 0 || !items[i].replacement) {
            CU_LOGE("[%s] repatchCodeBatch[%zu] refused: invalid handle=%d or null replacement",
                    owner.c_str(), i, items[i].handle);
            return CU_PATCH_ERR_INVALID;
        }
        size_t found = g_patches.size();
        for (size_t j = 0; j < g_patches.size(); ++j) {
            if (g_patches[j].handle == items[i].handle) { found = j; break; }
        }
        if (found == g_patches.size()) {
            CU_LOGE("[%s] repatchCodeBatch[%zu] refused: unknown patch handle #%d",
                    owner.c_str(), i, items[i].handle);
            return CU_PATCH_ERR_INVALID;
        }
        if (g_patches[found].owner != owner) {
            CU_LOGE("[%s] repatchCodeBatch[%zu] #%d refused: owned by '%s'",
                    owner.c_str(), i, items[i].handle, g_patches[found].owner.c_str());
            return CU_PATCH_ERR_INVALID;
        }
        for (size_t k = 0; k < i; ++k) {
            if (recIdx[k] == found) {
                CU_LOGE("[%s] repatchCodeBatch[%zu] refused: duplicate patch handle #%d",
                        owner.c_str(), i, items[i].handle);
                return CU_PATCH_ERR_INVALID;
            }
        }
        const PatchRecord& rec = g_patches[found];
        if (!isExecutableRange(rec.target, rec.size)) {
            CU_LOGE("[%s] repatchCodeBatch #%d @ %s refused: target no longer executable",
                    owner.c_str(), rec.handle, formatTarget(rec.target, g_img, rec.label.c_str()).c_str());
            return CU_PATCH_ERR_FAILED;
        }
        // Fast pre-check before suspending threads when pages are readable.
        uint8_t cur[kMaxPatchSize]{};
        if (safeCopy((const void*)rec.target, cur, rec.size)) {
            if (memcmp(cur, rec.replacement.data(), rec.size) != 0) {
                CU_LOGE("[%s] repatchCodeBatch #%d @ %s refused: byte mismatch (expected [%s], actual [%s])",
                        owner.c_str(), rec.handle,
                        formatTarget(rec.target, g_img, rec.label.c_str()).c_str(),
                        hexBytes(rec.replacement.data(), rec.size).c_str(),
                        hexBytes(cur, rec.size).c_str());
                return CU_PATCH_ERR_MISMATCH;
            }
        }
        recIdx[i] = found;
        batch[i] = { rec.target, rec.replacement.data(),
                     static_cast<const uint8_t*>(items[i].replacement), rec.size };
    }

    enableWaitingLocked();                             // as in patchCode
    int rc = writeCodeBatchFrozen(batch, count);
    if (rc != CU_PATCH_OK) {
        CU_LOGE("[%s] repatchCodeBatch (%zu sites) failed (%d) - all sites left unchanged",
                owner.c_str(), count, rc);
        return rc;
    }

    for (size_t i = 0; i < count; ++i) {
        PatchRecord& rec = g_patches[recIdx[i]];
        memcpy(rec.replacement.data(), items[i].replacement, rec.size);
    }
    CU_LOGI("[%s] repatchCodeBatch: atomically updated %zu patch site(s) in 1 freeze",
            owner.c_str(), count);
    return CU_PATCH_OK;
}

static int revertRecordLocked(size_t idx, bool* outVanished = nullptr)
{
    if (outVanished) *outVanished = false;
    PatchRecord rec = g_patches[idx];
    std::string desc = formatTarget(rec.target, g_img, rec.label.c_str());
    if (!isExecutableRange(rec.target, rec.size)) {
        CU_LOGW("[%s] patch #%d revert @ %s: target memory no longer mapped executable - dropping record",
                rec.owner.c_str(), rec.handle, desc.c_str());
        g_patches.erase(g_patches.begin() + idx);
        if (outVanished) *outVanished = true;
        return CU_PATCH_ERR_FAILED;
    }
    int rc = writeCodeFrozen(rec.target, rec.replacement.data(), rec.original.data(), rec.size);
    if (rc != CU_PATCH_OK) {
        CU_LOGE("[%s] patch #%d revert @ %s failed (%d)", rec.owner.c_str(), rec.handle, desc.c_str(), rc);
        return rc;
    }
    g_patches.erase(g_patches.begin() + idx);
    CU_LOGI("[%s] patch #%d reverted @ %s (%zu B restored to [%s])",
            rec.owner.c_str(), rec.handle, desc.c_str(), rec.size,
            hexBytes(rec.original.data(), rec.size).c_str());
    return CU_PATCH_OK;
}

// Fast-path batched revert (1 freeze for up to kMaxBatchSize records). Returns true if every
// requested record was reverted cleanly; false leaves g_patches untouched so caller can fall
// back to per-record revert.
static bool tryRevertBatchLocked(const std::vector<size_t>& indices, bool* outNotFrozen = nullptr)
{
    if (indices.empty() || indices.size() > kMaxBatchSize) return false;
    FrozenWriteItem batch[kMaxBatchSize]{};
    for (size_t i = 0; i < indices.size(); ++i) {
        const PatchRecord& rec = g_patches[indices[i]];
        if (!isExecutableRange(rec.target, rec.size)) return false;
        batch[i] = { rec.target, rec.replacement.data(), rec.original.data(), rec.size };
    }
    if (writeCodeBatchFrozen(batch, indices.size(), outNotFrozen) != CU_PATCH_OK) return false;

    std::vector<size_t> sorted = indices;
    std::sort(sorted.begin(), sorted.end(), std::greater<size_t>());
    for (size_t idx : sorted) {
        PatchRecord rec = g_patches[idx];
        std::string desc = formatTarget(rec.target, g_img, rec.label.c_str());
        g_patches.erase(g_patches.begin() + idx);
        CU_LOGI("[%s] patch #%d reverted @ %s (%zu B restored to [%s])",
                rec.owner.c_str(), rec.handle, desc.c_str(), rec.size,
                hexBytes(rec.original.data(), rec.size).c_str());
    }
    return true;
}

int unpatchCode(int handle, const std::string& owner)
{
    if (handle <= 0) return CU_PATCH_ERR_INVALID;
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    for (size_t i = 0; i < g_patches.size(); ++i) {
        if (g_patches[i].handle == handle) {
            if (g_patches[i].owner != owner) {
                CU_LOGE("[%s] unpatchCode #%d refused: owned by '%s'",
                        owner.c_str(), handle, g_patches[i].owner.c_str());
                return CU_PATCH_ERR_INVALID;
            }
            return revertRecordLocked(i);
        }
    }
    return CU_PATCH_ERR_INVALID;
}

bool revertPatchesOf(const std::string& owner)
{
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    std::vector<size_t> matching;
    for (size_t i = 0; i < g_patches.size(); ++i) {
        if (g_patches[i].owner == owner) matching.push_back(i);
    }
    if (!matching.empty() && tryRevertBatchLocked(matching)) return true;

    bool allClean = true;
    for (size_t i = g_patches.size(); i-- > 0;) {
        if (g_patches[i].owner != owner) continue;
        bool vanished = false;
        int rc = revertRecordLocked(i, &vanished);
        if (rc != CU_PATCH_OK && !vanished) allClean = false;
    }
    return allClean;
}

// Cubase is closing: one pass. The mods' DLLs stay mapped until the process ends, so a patch that cannot be taken back
// stays in, and trying again would only make Cubase close later. A patch that needs one of its mod's hooks is safe then only
// with keepHooksOnExit: the other hooks are disabled right after this.
void revertAllPatches()
{
    watchdog::PauseGuard pause;
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    if (g_patches.empty()) return;
    const size_t n = g_patches.size();
    std::vector<size_t> all(n);
    for (size_t i = 0; i < n; ++i) all[i] = i;
    bool notFrozen = false;
    if (n > kMaxBatchSize || !tryRevertBatchLocked(all, &notFrozen)) {
        // One by one only when the batch failed over a patch of its own, not when the threads could not be stopped at all.
        if (!notFrozen) for (size_t i = n; i-- > 0;) revertRecordLocked(i);
    }
    if (!g_patches.empty())
        CU_LOGW("patches: %zu of %zu could not be taken back and stay in until Cubase has closed%s", g_patches.size(), n,
                notFrozen ? " (its threads could not all be stopped)" : "");
}

bool hasActivePatches(const std::string& owner)
{
    std::lock_guard<LoaderMutex> lk(g_patchMx);
    for (const auto& p : g_patches) if (p.owner == owner) return true;
    return false;
}

} // namespace cucu::hooks
