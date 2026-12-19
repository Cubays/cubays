#include <windows.h>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <mutex>
#include <vector>
#include "log.h"
#include "watchdog.h"

namespace cucu::watchdog {

namespace {

constexpr ULONGLONG kStallMs = 2000;
constexpr int kMaxFrames = 48;
constexpr int kSamples = 3;
constexpr size_t kMaxStackCopy = 256 * 1024;
constexpr ULONG kThreadBasicInformation = 0;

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

// Verify MSVC x64 CONTEXT integer register order (Rax=0 .. R15=15).
static_assert(offsetof(CONTEXT, Rsp) - offsetof(CONTEXT, Rax) == 4 * sizeof(DWORD64), "CONTEXT Rsp index");
static_assert(offsetof(CONTEXT, Rbp) - offsetof(CONTEXT, Rax) == 5 * sizeof(DWORD64), "CONTEXT Rbp index");
static_assert(offsetof(CONTEXT, R15) - offsetof(CONTEXT, Rax) == 15 * sizeof(DWORD64), "CONTEXT R15 index");

NtQueryInformationThreadFn getNtQueryInformationThread()
{
    static NtQueryInformationThreadFn fn = [] {
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        return nt ? reinterpret_cast<NtQueryInformationThreadFn>(GetProcAddress(nt, "NtQueryInformationThread")) : nullptr;
    }();
    return fn;
}

struct WorkerState {
    HANDLE ui = nullptr;
    void* tebBase = nullptr;
    std::atomic<bool> run{ true };
    std::atomic<ULONGLONG> beat{ 0 };
    StackSnapshot snap;
};

std::atomic<WorkerState*> g_activeState{ nullptr };
std::atomic<int> g_pauseCount{ 0 };
std::mutex g_sampleMx;
HANDLE g_thread = nullptr;

// Plain SEH helper (no C++ destructors): runs while `thread` is suspended.
// Zero locks, zero heap allocations, zero RtlLookupFunctionEntry / RtlVirtualUnwind.
bool captureFrozenGuarded(HANDLE thread, void* tebBase, CONTEXT* ctx,
                          uint8_t* dst, size_t maxBytes, uint64_t* outLo, size_t* outLen)
{
    *outLo = 0;
    *outLen = 0;
    memset(ctx, 0, sizeof(*ctx));
    ctx->ContextFlags = CONTEXT_INTEGER | CONTEXT_CONTROL;
    if (!GetThreadContext(thread, ctx)) return false;

    __try {
        uint64_t rsp = ctx->Rsp;
        uint64_t lo = rsp;
        uint64_t hi = 0;
        if (tebBase) {
            const auto* tib = static_cast<const NT_TIB*>(tebBase);
            uint64_t stackBase = reinterpret_cast<uint64_t>(tib->StackBase);
            uint64_t stackLimit = reinterpret_cast<uint64_t>(tib->StackLimit);
            if (stackBase > stackLimit && rsp >= stackLimit && rsp < stackBase) {
                hi = stackBase;
            }
        }
        if (hi <= lo) {
            // Fallback without TEB bounds: stay inside the current 4 KB page.
            hi = (lo + 4096) & ~uint64_t(4095);
        }
        size_t want = static_cast<size_t>(hi - lo);
        if (want > maxBytes) want = maxBytes;
        if (want > 0) {
            memcpy(dst, reinterpret_cast<const void*>(lo), want);
            *outLo = lo;
            *outLen = want;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *outLo = 0;
        *outLen = 0;
    }
    return true;
}

bool readMemGuarded(const void* src, void* dst, size_t len)
{
    __try {
        memcpy(dst, src, len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool readStack64(const StackSnapshot& snap, uint64_t addr, uint64_t* out)
{
    if (snap.stackBytes.empty() || addr < snap.stackLo) return false;
    uint64_t off = addr - snap.stackLo;
    if (off > snap.stackBytes.size() || snap.stackBytes.size() - off < sizeof(uint64_t)) return false;
    memcpy(out, snap.stackBytes.data() + off, sizeof(uint64_t));
    return true;
}

DWORD64& gpr(CONTEXT& ctx, unsigned idx)
{
    return (&ctx.Rax)[idx];
}

// Checks whether `rip` sits in a standard x64 epilog (`add rsp, imm` / `lea rsp, [reg+disp]`,
// zero or more `pop r64`, then `ret` / `ret imm16` / `rep ret` / tail `jmp`). A `jmp` is only
// accepted as a tail-call epilog end after a matching stack-restore / pop sequence and (for
// direct jumps) only when its target leaves [BeginAddress, EndAddress).
bool tryUnwindEpilog(const StackSnapshot& snap, CONTEXT& ctx, DWORD64 imageBase,
                     const RUNTIME_FUNCTION* fe, bool* outPoppedRet)
{
    *outPoppedRet = false;
    uint8_t code[32]{};
    if (!readMemGuarded(reinterpret_cast<const void*>(ctx.Rip), code, sizeof(code))) return false;

    CONTEXT tmp = ctx;
    size_t i = 0;
    bool hadRestore = false;

    // Optional stack-pointer restore: add rsp, imm8/imm32 (positive) or lea rsp, [reg+disp]
    if (i + 4 <= sizeof(code) && code[i] == 0x48 && code[i + 1] == 0x83 && code[i + 2] == 0xC4) {
        int8_t imm = static_cast<int8_t>(code[i + 3]);
        if (imm > 0) {
            tmp.Rsp += imm;
            i += 4;
            hadRestore = true;
        }
    } else if (i + 7 <= sizeof(code) && code[i] == 0x48 && code[i + 1] == 0x81 && code[i + 2] == 0xC4) {
        int32_t imm = 0;
        memcpy(&imm, code + i + 3, 4);
        if (imm > 0) {
            tmp.Rsp += imm;
            i += 7;
            hadRestore = true;
        }
    } else if (i + 3 <= sizeof(code) && (code[i] == 0x48 || code[i] == 0x49) && code[i + 1] == 0x8D) {
        uint8_t modrm = code[i + 2];
        uint8_t mod = (modrm >> 6) & 3;
        uint8_t reg = (modrm >> 3) & 7;
        uint8_t rm  = modrm & 7;
        if (reg == 4 && (mod == 1 || mod == 2)) {      // lea rsp, [base + disp8/disp32]
            unsigned baseReg = rm | ((code[i] & 1) ? 8u : 0u);
            size_t dispOff = i + 3;
            bool ok = true;
            if (rm == 4) {                             // SIB byte
                if (i + 4 > sizeof(code)) ok = false;
                else {
                    uint8_t sib = code[i + 3];
                    if ((sib & 0x38) != 0x20) ok = false;   // index must be none (4)
                    baseReg = (sib & 7) | ((code[i] & 1) ? 8u : 0u);
                    dispOff = i + 4;
                }
            }
            if (ok) {
                if (mod == 1 && dispOff + 1 <= sizeof(code)) {
                    int8_t disp = static_cast<int8_t>(code[dispOff]);
                    tmp.Rsp = gpr(tmp, baseReg) + disp;
                    i = dispOff + 1;
                    hadRestore = true;
                } else if (mod == 2 && dispOff + 4 <= sizeof(code)) {
                    int32_t disp = 0;
                    memcpy(&disp, code + dispOff, 4);
                    tmp.Rsp = gpr(tmp, baseReg) + disp;
                    i = dispOff + 4;
                    hadRestore = true;
                }
            }
        }
    }

    // Zero or more pop r64 (58..5F or 41 58..5F)
    while (i < sizeof(code)) {
        if (code[i] >= 0x58 && code[i] <= 0x5F) {
            unsigned r = code[i] - 0x58;
            if (r == 4) return false;                  // pop rsp is not a standard epilog
            uint64_t val = 0;
            if (!readStack64(snap, tmp.Rsp, &val)) return false;
            gpr(tmp, r) = val;
            tmp.Rsp += 8;
            i += 1;
            hadRestore = true;
        } else if (i + 1 < sizeof(code) && code[i] == 0x41 && code[i + 1] >= 0x58 && code[i + 1] <= 0x5F) {
            unsigned r = 8 + (code[i + 1] - 0x58);
            uint64_t val = 0;
            if (!readStack64(snap, tmp.Rsp, &val)) return false;
            gpr(tmp, r) = val;
            tmp.Rsp += 8;
            i += 2;
            hadRestore = true;
        } else {
            break;
        }
    }

    if (i >= sizeof(code)) return false;
    const DWORD64 fnBegin = imageBase + fe->BeginAddress;
    const DWORD64 fnEnd   = imageBase + fe->EndAddress;
    bool isEnd = false;
    uint16_t retPop = 0;
    if (code[i] == 0xC3) {
        isEnd = true;
    } else if (code[i] == 0xF3 && i + 1 < sizeof(code) && code[i + 1] == 0xC3) {
        isEnd = true;
    } else if (code[i] == 0xC2 && i + 2 < sizeof(code)) {
        memcpy(&retPop, code + i + 1, 2);
        isEnd = true;
    } else if (hadRestore && code[i] == 0xEB && i + 2 <= sizeof(code)) {
        DWORD64 target = ctx.Rip + i + 2 + static_cast<int8_t>(code[i + 1]);
        isEnd = (target < fnBegin || target >= fnEnd);
    } else if (hadRestore && code[i] == 0xE9 && i + 5 <= sizeof(code)) {
        int32_t rel = 0;
        memcpy(&rel, code + i + 1, 4);
        DWORD64 target = ctx.Rip + i + 5 + rel;
        isEnd = (target < fnBegin || target >= fnEnd);
    } else if (hadRestore &&
               ((code[i] == 0xFF && i + 1 < sizeof(code) && (code[i + 1] & 0x38) == 0x20) ||
                (code[i] == 0x48 && i + 2 < sizeof(code) && code[i + 1] == 0xFF && (code[i + 2] & 0x38) == 0x20))) {
        isEnd = true;
    }
    if (!isEnd) return false;

    uint64_t nextRip = 0;
    if (!readStack64(snap, tmp.Rsp, &nextRip)) return false;
    tmp.Rip = nextRip;
    tmp.Rsp += 8 + retPop;
    ctx = tmp;
    *outPoppedRet = true;
    return true;
}

struct UnwindCode {
    uint8_t codeOffset;
    uint8_t unwindOp : 4;
    uint8_t opInfo   : 4;
};

struct UnwindInfoHeader {
    uint8_t version : 3;
    uint8_t flags   : 5;
    uint8_t sizeOfProlog;
    uint8_t countOfCodes;
    uint8_t frameRegister : 4;
    uint8_t frameOffset   : 4;
};

constexpr uint8_t kUwopPushNonvol    = 0;
constexpr uint8_t kUwopAllocLarge    = 1;
constexpr uint8_t kUwopAllocSmall    = 2;
constexpr uint8_t kUwopSetFpreg      = 3;
constexpr uint8_t kUwopSaveNonvol    = 4;
constexpr uint8_t kUwopSaveNonvolFar = 5;
constexpr uint8_t kUwopEpilog        = 6;
constexpr uint8_t kUwopSpareCode     = 7;
constexpr uint8_t kUwopSaveXmm128    = 8;
constexpr uint8_t kUwopSaveXmm128Far = 9;
constexpr uint8_t kUwopPushMachFrame = 10;
constexpr uint8_t kUnwFlagChainInfo  = 0x04;

bool unwindOneFrame(const StackSnapshot& snap, CONTEXT& ctx, DWORD64 imageBase, const RUNTIME_FUNCTION* fe)
{
    uint64_t ripRva = ctx.Rip - imageBase;
    uint64_t prologOff = (ripRva >= fe->BeginAddress) ? (ripRva - fe->BeginAddress) : 0;

    RUNTIME_FUNCTION cur = *fe;
    bool inFirstBlock = true;
    bool machFrame = false;

    for (int hop = 0; hop < 16; ++hop) {
        const uint8_t* uiAddr = reinterpret_cast<const uint8_t*>(imageBase + (cur.UnwindData & ~DWORD(1)));
        UnwindInfoHeader hdr{};
        if (!readMemGuarded(uiAddr, &hdr, sizeof(hdr))) return false;
        if (hdr.version != 1 && hdr.version != 2) return false;

        if (inFirstBlock && prologOff >= hdr.sizeOfProlog) {
            bool popped = false;
            if (tryUnwindEpilog(snap, ctx, imageBase, fe, &popped) && popped) return true;
        }

        uint16_t rawCodes[256]{};
        if (hdr.countOfCodes > 256) return false;
        if (hdr.countOfCodes > 0 && !readMemGuarded(uiAddr + 4, rawCodes, hdr.countOfCodes * sizeof(uint16_t)))
            return false;

        uint64_t effPrologOff = inFirstBlock ? prologOff : 0xFFFFFFFFull;

        // Determine if frameRegister is established for SAVE_NONVOL addressing.
        bool fpEstablished = false;
        if (hdr.frameRegister != 0 && hdr.frameRegister < 16) {
            for (unsigned idx = 0; idx < hdr.countOfCodes;) {
                UnwindCode c{};
                memcpy(&c, &rawCodes[idx], 2);
                unsigned slots = 1;
                switch (c.unwindOp) {
                case kUwopAllocLarge:    slots = (c.opInfo == 0) ? 2 : 3; break;
                case kUwopSaveNonvol:
                case kUwopSaveXmm128:    slots = 2; break;
                case kUwopSaveNonvolFar:
                case kUwopSaveXmm128Far:
                case kUwopSpareCode:     slots = 3; break;
                default:                 slots = 1; break;
                }
                if (c.unwindOp == kUwopSetFpreg && c.codeOffset <= effPrologOff) {
                    fpEstablished = true;
                    break;
                }
                idx += slots;
            }
        }
        uint64_t saveBase = fpEstablished
            ? (gpr(ctx, hdr.frameRegister) - static_cast<uint64_t>(hdr.frameOffset) * 16)
            : ctx.Rsp;

        for (unsigned idx = 0; idx < hdr.countOfCodes;) {
            UnwindCode c{};
            memcpy(&c, &rawCodes[idx], 2);
            unsigned slots = 1;
            switch (c.unwindOp) {
            case kUwopAllocLarge:    slots = (c.opInfo == 0) ? 2 : 3; break;
            case kUwopSaveNonvol:
            case kUwopSaveXmm128:    slots = 2; break;
            case kUwopSaveNonvolFar:
            case kUwopSaveXmm128Far:
            case kUwopSpareCode:     slots = 3; break;
            default:                 slots = 1; break;
            }
            if (idx + slots > hdr.countOfCodes) return false;

            if (c.codeOffset <= effPrologOff) {
                switch (c.unwindOp) {
                case kUwopPushNonvol: {
                    uint64_t val = 0;
                    if (!readStack64(snap, ctx.Rsp, &val)) return false;
                    gpr(ctx, c.opInfo) = val;
                    ctx.Rsp += 8;
                    break;
                }
                case kUwopAllocLarge: {
                    uint64_t sz = 0;
                    if (c.opInfo == 0) {
                        sz = static_cast<uint64_t>(rawCodes[idx + 1]) * 8;
                    } else {
                        uint32_t raw = 0;
                        memcpy(&raw, &rawCodes[idx + 1], 4);
                        sz = raw;
                    }
                    ctx.Rsp += sz;
                    break;
                }
                case kUwopAllocSmall:
                    ctx.Rsp += static_cast<uint64_t>(c.opInfo) * 8 + 8;
                    break;
                case kUwopSetFpreg:
                    if (hdr.frameRegister != 0 && hdr.frameRegister < 16) {
                        ctx.Rsp = gpr(ctx, hdr.frameRegister) - static_cast<uint64_t>(hdr.frameOffset) * 16;
                    }
                    break;
                case kUwopSaveNonvol: {
                    uint64_t off = static_cast<uint64_t>(rawCodes[idx + 1]) * 8;
                    uint64_t val = 0;
                    if (!readStack64(snap, saveBase + off, &val)) return false;
                    gpr(ctx, c.opInfo) = val;
                    break;
                }
                case kUwopSaveNonvolFar: {
                    uint32_t off = 0;
                    memcpy(&off, &rawCodes[idx + 1], 4);
                    uint64_t val = 0;
                    if (!readStack64(snap, saveBase + off, &val)) return false;
                    gpr(ctx, c.opInfo) = val;
                    break;
                }
                case kUwopPushMachFrame: {
                    uint64_t frameBase = ctx.Rsp + (c.opInfo ? 8 : 0);
                    uint64_t nextRip = 0, nextRsp = 0;
                    if (!readStack64(snap, frameBase, &nextRip) || !readStack64(snap, frameBase + 24, &nextRsp))
                        return false;
                    ctx.Rip = nextRip;
                    ctx.Rsp = nextRsp;
                    machFrame = true;
                    break;
                }
                case kUwopEpilog:
                case kUwopSpareCode:
                case kUwopSaveXmm128:
                case kUwopSaveXmm128Far:
                    break;
                default:
                    return false;
                }
            }
            idx += slots;
            if (machFrame) break;
        }

        if (machFrame) return true;

        if (hdr.flags & kUnwFlagChainInfo) {
            size_t chainOff = 4 + ((static_cast<size_t>(hdr.countOfCodes) + 1) & ~size_t(1)) * sizeof(uint16_t);
            if (!readMemGuarded(uiAddr + chainOff, &cur, sizeof(cur))) return false;
            inFirstBlock = false;
            continue;
        }

        uint64_t nextRip = 0;
        if (!readStack64(snap, ctx.Rsp, &nextRip)) return false;
        ctx.Rip = nextRip;
        ctx.Rsp += 8;
        return true;
    }
    return false;
}

std::wstring modulePathOf(const void* address)
{
    HMODULE mod = nullptr;
    wchar_t path[MAX_PATH]{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)address, &mod) && mod)
        GetModuleFileNameW(mod, path, MAX_PATH);
    return path;
}

// Returns true when a Warning was logged. `startupOver`: see StartupClock; a stall while Cubase starts is one Info line.
bool sample(WorkerState& st, ULONGLONG stalledMs, int index, bool startupOver)
{
    bool captured = false;
    {
        std::unique_lock<std::mutex> lk(g_sampleMx, std::try_to_lock);
        if (!lk.owns_lock() || g_pauseCount.load(std::memory_order_acquire) > 0) return false;
        captured = captureThreadStack(st.ui, st.tebBase, st.snap, kMaxStackCopy);
    }
    if (!captured) return false;

    DWORD64 pcs[kMaxFrames];
    int n = unwindSnapshot(st.snap, pcs, kMaxFrames);
    std::vector<std::wstring> mods;
    bool own = false;
    for (int i = 0; i < n; ++i) {
        mods.push_back(modulePathOf((const void*)pcs[i]));
        own = own || isOwnModulePath(mods.back());
    }
    if (stackWanted(startupOver, own, stalledMs)) {
        CU_LOGW("watchdog: UI thread not pumping for %llu ms (sample %d), %d frames:", stalledMs, index + 1, n);
        for (int i = 0; i < n; ++i) CU_LOGW("watchdog:   #%02d %s", i, describe((const void*)pcs[i]).c_str());
        return true;
    }
    if (index == 0 && n > 0) {
        wchar_t winDir[MAX_PATH]{};
        UINT len = GetWindowsDirectoryW(winDir, MAX_PATH);
        int k = firstOutsideDir(mods, len && len < MAX_PATH ? std::wstring(winDir) : std::wstring());
        CU_LOGI("watchdog: UI thread not pumping for %llu ms while Cubase starts, in %s (top frame %s): start-up work, no stack logged",
                stalledMs, k < 0 ? "Windows code only" : describe((const void*)pcs[k]).c_str(), describe((const void*)pcs[0]).c_str());
    }
    return false;
}

DWORD WINAPI loop(void* arg)
{
    auto* st = static_cast<WorkerState*>(arg);
    int samples = 0;
    bool warned = false;                 // a Warning was logged for this stall
    bool longSampled = false;            // the kLongStallMs sample of this stall was taken
    ULONGLONG lastStalled = 0;
    StartupClock clock;
    clock.begin(GetTickCount64());
    while (st->run.load(std::memory_order_acquire)) {
        Sleep(200);
        if (!st->run.load(std::memory_order_acquire)) break;
        ULONGLONG b = st->beat.load(std::memory_order_relaxed);
        if (!b) continue;
        ULONGLONG now = GetTickCount64();
        ULONGLONG stalled = now - b;
        clock.poll(now, stalled);
        if (stalled < kStallMs) {
            if (samples) {
                if (warned) CU_LOGW("watchdog: UI thread pumping again after about %llu ms", lastStalled);
                else CU_LOGI("watchdog: UI thread pumping again after about %llu ms", lastStalled);
            }
            samples = 0;
            warned = false;
            longSampled = false;
            continue;
        }
        lastStalled = stalled;
        if (samples < kSamples && stalled >= (kStallMs << samples)) warned |= sample(*st, stalled, samples++, clock.over);
        else if (samples >= kSamples && !longSampled && stalled >= kLongStallMs) {
            if (sample(*st, stalled, kSamples, clock.over)) { warned = true; longSampled = true; }   // a try that could not capture is repeated
        }
    }
    return 0;
}

} // namespace

void StartupClock::poll(ULONGLONG now, ULONGLONG beatAgeMs)
{
    if (over) return;
    if (beatAgeMs >= kBusyMs) since = now;
    else if (now - since >= kSettleMs) over = true;
}

bool stackWanted(bool startupOver, bool ownCodeOnStack, ULONGLONG stalledMs)
{
    return startupOver || ownCodeOnStack || stalledMs >= kLongStallMs;
}

namespace {
std::wstring lowerSlash(const std::wstring& s)
{
    std::wstring r = s;
    for (auto& c : r) c = c == L'/' ? L'\\' : static_cast<wchar_t>(towlower(c));
    return r;
}
} // namespace

bool isOwnModulePath(const std::wstring& path)
{
    std::wstring p = lowerSlash(path);
    size_t slash = p.find_last_of(L'\\');
    if ((slash == std::wstring::npos ? p : p.substr(slash + 1)) == L"cubays.dll") return true;   // the stub
    return p.find(L"\\cubays\\") != std::wstring::npos;
}

int firstOutsideDir(const std::vector<std::wstring>& modulePaths, const std::wstring& systemDir)
{
    std::wstring d = lowerSlash(systemDir);
    while (!d.empty() && d.back() == L'\\') d.pop_back();
    if (!d.empty()) d += L'\\';
    for (size_t i = 0; i < modulePaths.size(); ++i) {
        std::wstring p = lowerSlash(modulePaths[i]);
        if (d.empty() || p.compare(0, d.size(), d) != 0) return static_cast<int>(i);
    }
    return -1;
}

bool parseEnabledEnv(const wchar_t* value)
{
    if (!value) return false;
    while (*value && iswspace(*value)) ++value;
    size_t len = wcslen(value);
    while (len > 0 && iswspace(value[len - 1])) --len;
    if (len == 0) return false;
    std::wstring s(value, len);
    for (auto& ch : s) ch = static_cast<wchar_t>(towlower(ch));
    return s == L"1" || s == L"true" || s == L"yes" || s == L"on";
}

bool isEnabled()
{
    wchar_t buf[32]{};
    DWORD n = GetEnvironmentVariableW(L"CUBAYS_WATCHDOG", buf, _countof(buf));
    if (n == 0 || n >= _countof(buf)) return false;
    return parseEnabledEnv(buf);
}

void* queryThreadTeb(HANDLE thread)
{
    if (!thread) return nullptr;
    auto fn = getNtQueryInformationThread();
    if (!fn) return nullptr;
    ThreadBasicInfo tbi{};
    if (fn(thread, kThreadBasicInformation, &tbi, sizeof(tbi), nullptr) < 0) return nullptr;
    return tbi.tebBase;
}

bool captureThreadStack(HANDLE thread, void* tebBase, StackSnapshot& out, size_t maxBytes)
{
    if (!thread || maxBytes == 0) return false;
    if (out.stackBytes.size() < maxBytes) out.stackBytes.resize(maxBytes);
    uint64_t lo = 0;
    size_t copied = 0;
    bool ok = false;
    if (SuspendThread(thread) == (DWORD)-1) return false;
    ok = captureFrozenGuarded(thread, tebBase, &out.ctx, out.stackBytes.data(), maxBytes, &lo, &copied);
    ResumeThread(thread);
    if (!ok) {
        out.stackLo = 0;
        out.stackBytes.clear();
        return false;
    }
    out.stackLo = lo;
    out.stackBytes.resize(copied);
    return true;
}

int unwindSnapshot(const StackSnapshot& snap, DWORD64* pcs, int maxFrames)
{
    if (!pcs || maxFrames <= 0) return 0;
    CONTEXT ctx = snap.ctx;
    int n = 0;
    while (n < maxFrames && ctx.Rip) {
        pcs[n++] = ctx.Rip;
        DWORD64 prevRsp = ctx.Rsp;
        DWORD64 prevRip = ctx.Rip;
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(ctx.Rip, &imageBase, nullptr);
        if (!fe) {
            uint64_t nextRip = 0;
            if (!readStack64(snap, ctx.Rsp, &nextRip)) break;
            ctx.Rip = nextRip;
            ctx.Rsp += 8;
        } else {
            if (!unwindOneFrame(snap, ctx, imageBase, fe)) break;
        }
        if (ctx.Rsp < prevRsp || (ctx.Rsp == prevRsp && ctx.Rip == prevRip)) break;
    }
    return n;
}

std::string describe(const void* address)
{
    HMODULE mod = nullptr;
    char buf[MAX_PATH + 32];
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)address, &mod) && mod) {
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(mod, path, MAX_PATH);
        const wchar_t* name = wcsrchr(path, L'\\');
        snprintf(buf, sizeof buf, "%s+0x%llx", narrow(name ? name + 1 : path).c_str(),
                 (unsigned long long)((uintptr_t)address - (uintptr_t)mod));
    } else {
        snprintf(buf, sizeof buf, "%p", address);
    }
    return buf;
}

void start(DWORD uiThreadId)
{
    if (g_thread || !isEnabled()) return;
    HANDLE ui = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, uiThreadId);
    if (!ui) { CU_LOGW("watchdog: OpenThread failed %lu", GetLastError()); return; }
    auto* st = new WorkerState();
    st->ui = ui;
    st->tebBase = queryThreadTeb(ui);
    st->snap.stackBytes.resize(kMaxStackCopy);
    g_activeState.store(st, std::memory_order_release);
    g_thread = CreateThread(nullptr, 0, &loop, st, 0, nullptr);
    if (!g_thread) {
        g_activeState.store(nullptr, std::memory_order_release);
        CloseHandle(ui);
        delete st;
        CU_LOGW("watchdog: CreateThread failed %lu", GetLastError());
    }
}

bool stopWithTimeout(DWORD timeoutMs)
{
    if (!g_thread) return true;
    WorkerState* st = g_activeState.exchange(nullptr, std::memory_order_acq_rel);
    if (st) st->run.store(false, std::memory_order_release);
    HANDLE th = g_thread;
    g_thread = nullptr;
    DWORD w = WaitForSingleObject(th, timeoutMs);
    if (w == WAIT_OBJECT_0) {
        CloseHandle(th);
        if (st) {
            if (st->ui) CloseHandle(st->ui);
            delete st;
        }
        return true;
    }
    // Worker thread is still running: intentionally leak handles and WorkerState
    // so it never dereferences freed state or touches a closed/recycled handle.
    CU_LOGW("watchdog: worker thread did not exit within %lu ms; leaving handles open", (unsigned long)timeoutMs);
    return false;
}

void stop()
{
    stopWithTimeout(2000);
}

void beat()
{
    if (WorkerState* st = g_activeState.load(std::memory_order_acquire))
        st->beat.store(GetTickCount64(), std::memory_order_relaxed);
}

void pauseSampling()
{
    g_pauseCount.fetch_add(1, std::memory_order_acq_rel);
    // Fence: wait for any in-flight captureThreadStack() to finish ResumeThread(ui) and release g_sampleMx.
    std::lock_guard<std::mutex> lk(g_sampleMx);
}

void resumeSampling()
{
    g_pauseCount.fetch_sub(1, std::memory_order_acq_rel);
}

} // namespace cucu::watchdog
