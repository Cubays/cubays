#pragma once
// Shared internal ASynthSlot::setFx per-slot thread-local guard for cubays.exp.plugins and
// cubays.exp.mixer_history. Whichever service initializes first includes makeHookSpec() in its
// own single hooks::installCoreBatch(..., keepOnExit=false) and calls markHooked() on success
// (R2-L3), so any batch failure rolls ASynthSlot::setFx back atomically.
#include <cstddef>
#include <cstdint>
#include "hooks.h"

namespace cucu::service::synth_setfx {

inline constexpr size_t kMaxDepth = 32;

// Pure per-thread slot stack (unit-tested offline in service_plugins_selftest.cpp).
struct Stack {
    const void* slots[kMaxDepth]{};
    size_t      depth = 0;

    bool push(const void* slot)
    {
        if (!slot || depth >= kMaxDepth) return false;
        slots[depth++] = slot;
        return true;
    }
    void pop(bool pushed)
    {
        if (pushed && depth > 0) --depth;
    }
    bool contains(const void* slot) const
    {
        if (!slot || depth == 0) return false;
        for (size_t i = 0; i < depth; ++i)
            if (slots[i] == slot) return true;
        return false;
    }
    bool any() const { return depth > 0; }
};

bool hooked();
hooks::HookSpec makeHookSpec(uintptr_t target);
void markHooked();

bool isSlotInSetFx(const void* slot);
bool anyInSetFx();

} // namespace cucu::service::synth_setfx
