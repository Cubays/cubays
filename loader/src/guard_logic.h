#pragma once
// The core-only rule of the fault guard (runtime.cpp callGuarded / callCoreOnly), header-only so the service selftest
// checks it offline.

namespace cucu::guard {

// A guard's fault is core-only (never put on the mod that called in): a callCoreOnly guard, or a plain callCore inside
// one on the same thread. A guard with an owner (callMod, the loader's own views) is never core-only, and the guards
// inside it start fresh: those are its own host calls, blamed as usual.
inline bool coreOnlyFor(bool hasOwner, bool asked, bool inherited)
{
    return !hasOwner && (asked || inherited);
}

// The per-thread "inside a core-only guard" flag for the guards nested in this one: entered by each guard, restored
// on every way out (return, caught fault, and a passed-on SEH unwind: GuardScope::restore from sehRun's __finally).
// Trivially destructible, so it may live in a frame with __try.
struct CoreOnlyScope {
    bool* slot = nullptr;
    bool prev = false;
    void enter(bool* s, bool now)
    {
        slot = s;
        prev = *s;
        *s = now;
    }
    void restore()
    {
        if (!slot) return;
        *slot = prev;
        slot = nullptr;
    }
};

} // namespace cucu::guard
