#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct CuRepatchItem;

namespace cucu::hooks {

// Image of the host executable (Cubase NN.exe) as loaded.
struct Image {
    uintptr_t base = 0;
    size_t    size = 0;
    uintptr_t textBegin = 0, textEnd = 0;
    uintptr_t rdataBegin = 0, rdataEnd = 0;
    std::wstring path;
    std::string  version;   // file version, e.g. "16.0.5.174"
};

const Image& host();
bool init();
void shutdown();

// "48 8B ?? ?? E8" style signature, '?' or '??' = wildcard.
// Returns all matches inside .text (or the whole image if wholeImage).
std::vector<uintptr_t> scan(const char* sig, bool wholeImage = false);
uintptr_t scanUnique(const char* sig, const char* what);

// Resolve a rel32 operand found at insn+opOffset (insn length insnLen).
uintptr_t rel32(uintptr_t insn, int opOffset, int insnLen);

// Find vtable of an MSVC RTTI class by its decorated TypeDescriptor name,
// e.g. ".?AVModulatorsZoneTabComponent@GUI@Modulators@Automation@Steinberg@@".
// colOffset selects the sub-object vtable (0 = primary).
uintptr_t vtableOf(const char* rttiName, uint32_t colOffset = 0);

// Primary or secondary vtables of several RTTI classes in one pass over the image (vtableOf walks the
// whole image per call). Result[i] is 0 when specs[i] has no matching vtable.
std::vector<uintptr_t> vtablesOf(const std::vector<std::string>& rttiNames);
std::vector<uintptr_t> vtablesOf(const std::vector<std::pair<std::string, uint32_t>>& specs);

bool isCodeAddr(uintptr_t a);   // inside an executable section of the host image

// Number of consecutive code pointers at the start of a vtable (slot indexes below it exist).
size_t vtableSlots(uintptr_t vtable);

// SEH-guarded memory copy (safe read of Cubase-owned structs).
bool safeCopy(const void* src, void* dst, size_t n);

// Decorated RTTI name of a live polymorphic object (".?AVAPluginSlot@Steinberg@@"), read from
// its vtable's complete object locator. Empty when the memory is unreadable or has no RTTI.
std::string rttiNameOf(const void* obj);

// Inline hook via MinHook. Returns false on failure; *orig receives trampoline.
bool install(uintptr_t target, void* detour, void** orig, const char* what);
bool enableAll();
// Core hooks (install) are created disabled and enabled together by enableAll. A lateStart step that faulted half way
// holds the ones it created: coreHookMark() before the step, holdCoreHooksFrom(mark) after; enableAll skips them.
size_t coreHookMark();
void holdCoreHooksFrom(size_t mark);
// Enables one core hook (install) now instead of at enableAll: for a hook that must be live while lateStart still
// runs (zonetab.cpp's channel column path check, used while the mods start). Already enabled counts as done.
bool enableNow(uintptr_t target);

// Chained hook for mods: several detours may target the same function. A second
// detour on the same target is installed on the previous detour, so every mod's
// `original` still reaches the next one in line. Enabled immediately.
bool hookChained(uintptr_t target, void* detour, void** orig,
                 const char* what, const char* owner = nullptr, bool keepOnExit = false);
void clearKeepOnExit(const std::string& owner);

// Several chained hooks created and enabled together (one MinHook freeze for all, under the lock hookChained takes), all or nothing: when
// one cannot be created or the enable fails, every hook of the batch is removed again and false is returned. `target`s must differ.
struct HookSpec { uintptr_t target; void* detour; void** orig; const char* what; };
bool hookChainedBatch(const HookSpec* specs, size_t count, const char* owner, bool keepOnExit);

// Verified code patching: replaces `size` bytes (1..64) at `target` with `replacement`
// iff the current bytes equal `expected`. Refuses overlaps with active patches or
// installed hooks. Suspends other threads during write + I-cache flush.
// Returns a positive patch handle (> 0) or a negative CuPatchResult.
int  patchCode(uintptr_t target, const void* expected, const void* replacement, size_t size,
               const std::string& owner, const char* label = nullptr);
int  repatchCodeBatch(const CuRepatchItem* items, size_t count, const std::string& owner);
int  unpatchCode(int handle, const std::string& owner);
bool revertPatchesOf(const std::string& owner);
void revertAllPatches();
bool hasActivePatches(const std::string& owner);

} // namespace cucu::hooks
