// Shared internal ASynthSlot::setFx per-slot thread-local guard (service_synth_setfx.h).
// Runs lock-free on any thread and invokes no mod callbacks.
#include <windows.h>
#include <atomic>
#include "log.h"
#include "service_synth_setfx.h"

namespace cucu::service::synth_setfx {

namespace {

using SynthSetFxFn = uintptr_t (__fastcall*)(void* synthSlot, void* params);
SynthSetFxFn g_origSynthSetFx = nullptr;
bool g_hooked = false;
thread_local Stack g_stack;
std::atomic<bool> g_depthWarned{ false };

// Plain-C SEH wrapper: MSVC /EHsc does not run C++ destructors during Win32 SEH unwinding.
uintptr_t callGuarded(void* synthSlot, void* params)
{
    bool pushed = false;
    if (synthSlot) {
        pushed = g_stack.push(synthSlot);
        if (!pushed && g_stack.depth >= kMaxDepth) {
            if (!g_depthWarned.exchange(true, std::memory_order_relaxed))
                CU_LOGW("ASynthSlot::setFx nesting depth reached %zu; suppressing skipped for slot %p",
                        kMaxDepth, synthSlot);
        }
    }
    uintptr_t ret = 0;
    __try {
        ret = g_origSynthSetFx(synthSlot, params);
    } __finally {
        g_stack.pop(pushed);
    }
    return ret;
}

__declspec(noinline) uintptr_t __fastcall hkSynthSetFx(void* synthSlot, void* params)
{
    return callGuarded(synthSlot, params);
}

} // namespace

bool hooked() { return g_hooked; }

hooks::HookSpec makeHookSpec(uintptr_t target)
{
    return { target, reinterpret_cast<void*>(&hkSynthSetFx), reinterpret_cast<void**>(&g_origSynthSetFx), "ASynthSlot::setFx" };
}

void markHooked() { g_hooked = true; }

bool isSlotInSetFx(const void* slot) { return g_stack.contains(slot); }

bool anyInSetFx() { return g_stack.any(); }

} // namespace cucu::service::synth_setfx
