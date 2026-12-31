#pragma once
// What the core services that call into Cubase share: the checks of an init function (a map offset is there, a vtable
// holds the slot, the slot holds the function) and one guarded call.
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include "cubase.h"
#include "hooks.h"
#include "symbols.h"

namespace cucu::service {

inline bool checkVtable(uintptr_t vt, int32_t slot, const char* cls, std::string& why)
{
    if (!vt || slot < 0 || hooks::vtableSlots(vt) <= static_cast<size_t>(slot)) {
        why = std::string("vtable check failed for ") + cls + " slot " + std::to_string(slot);
        return false;
    }
    return true;
}

inline bool requireOff(const char* name, int32_t& dst, std::string& why, bool allowZero = false)
{
    int32_t v = sym::off(name, -1);
    if (v < 0 || (!allowZero && v == 0)) {
        why = std::string("missing offset ") + name;
        return false;
    }
    dst = v;
    return true;
}

// A vtable slot a service calls: its map offset, the class and sub-object that have it, the function read behind it.
template <class S> struct SlotNeed { int32_t S::*slot; const char* offset; const char* cls; uint32_t sub; const char* fn; };

// The slot holds `wanted` itself, or the linker's single jump to it. In this order: a function that is hooked begins with a jump
// too. `readCode`: reads the first 5 bytes at an address.
template <class ReadCode> bool leadsTo(uintptr_t inSlot, uintptr_t wanted, ReadCode readCode)
{
    if (!wanted || inSlot == wanted) return wanted != 0;
    uint8_t code[5]{};
    int32_t rel = 0;
    if (!inSlot || !readCode(inSlot, code) || code[0] != 0xE9) return false;
    std::memcpy(&rel, code + 1, sizeof rel);
    return inSlot + sizeof code + static_cast<uintptr_t>(static_cast<intptr_t>(rel)) == wanted;
}

// Fills the slots of `s`; false: one of them does not hold the function that was read (or the linker's single jump to it).
template <class S> bool resolveSlots(S& s, const SlotNeed<S>* needs, size_t count, std::string& why)
{
    const auto readCode = [](uintptr_t at, uint8_t (&code)[5]) { return hooks::safeCopy(reinterpret_cast<const void*>(at), code, sizeof code); };
    std::vector<std::pair<std::string, uint32_t>> classes;
    for (size_t i = 0; i < count; ++i) classes.emplace_back(needs[i].cls, needs[i].sub);
    const std::vector<uintptr_t> vts = hooks::vtablesOf(classes);
    for (size_t i = 0; i < count; ++i) {
        const SlotNeed<S>& n = needs[i];
        uintptr_t fn = 0;
        if (!requireOff(n.offset, s.*n.slot, why) || !checkVtable(vts[i], s.*n.slot, n.cls, why)) return false;
        if (!hooks::safeCopy(reinterpret_cast<const uintptr_t*>(vts[i]) + s.*n.slot, &fn, sizeof fn) || !leadsTo(fn, sym::get(n.fn), readCode)) {
            why = std::string(n.offset) + " of " + n.cls + " is not " + n.fn;
            return false;
        }
    }
    return true;
}
template <class S, size_t N> bool resolveSlots(S& s, const SlotNeed<S> (&needs)[N], std::string& why) { return resolveSlots(s, needs, N, why); }

// One call into a plug-in or Cubase; false when it faulted. No object with a destructor in the frame of `fn`. A fault
// while this thread holds Cubase's UpdateHandler lock is passed on (cb::faultFilterOuter).
inline bool runGuarded(void (*fn)(void*), void* ctx)
{
    __try { fn(ctx); return true; }
    __except (cb::faultFilterOuter()) { return false; }
}

// 1: Cubase has a modal dialog open, its own or one of Windows' (the Open dialog); 0: none; -1: not known on this build.
// UI thread.
inline int dialogOpen()
{
    struct Ask { void* desktop; int32_t slot; uintptr_t fn; int answer; } a{};
    void** desktop = sym::trusted() ? reinterpret_cast<void**>(sym::get("gDesktop")) : nullptr;
    a.desktop = desktop ? *desktop : nullptr;
    a.slot = sym::off("UDesktop.vslot.isModal", -1);
    a.fn = sym::get("UDesktop::isModal");
    a.answer = -1;
    if (!a.desktop || a.slot < 0 || !a.fn) return -1;
    runGuarded([](void* p) {
        Ask& ask = *static_cast<Ask*>(p);
        if (cb::at<uintptr_t*>(ask.desktop, 0)[ask.slot] == ask.fn) ask.answer = cb::vcall<uint8_t>(ask.desktop, ask.slot) != 0;
    }, &a);
    return a.answer;
}

// 1: a drop-down list or another popup of Cubase is open, a window that closes when the user clicks elsewhere (a tooltip
// is none); it keeps what it was opened for. 0: none; -1: not known on this build. UI thread.
inline int popupOpen()
{
    // UDesktop::findWindow's filter: it calls accepts for each window until one says yes, and never deletes the filter.
    struct Filter {
        virtual void* deleting(unsigned) { return this; }
        // Project windows have the bit too, tooltips are of the same class without it.
        virtual bool  accepts(void* window)
        {
            return cb::isTypeOfCached(window, "UPopupWindow") && (cb::at<uint32_t>(window, flags) >> bit & 1);
        }
        int32_t flags, bit;
    } filter;
    filter.flags = sym::off("UWindow.flags", -1);
    filter.bit = sym::off("UWindow.flag.closeOnDeactivate", -1);
    struct Ask { void* desktop; void*(__fastcall* find)(void*, void*); Filter* filter; int answer; } a{};
    void** desktop = sym::trusted() ? reinterpret_cast<void**>(sym::get("gDesktop")) : nullptr;
    a.desktop = desktop ? *desktop : nullptr;
    a.find = sym::fn<void*(__fastcall*)(void*, void*)>("UDesktop::findWindow");
    a.filter = &filter;
    a.answer = -1;
    if (!a.desktop || !a.find || filter.flags < 0 || filter.bit < 0) return -1;
    runGuarded([](void* p) { Ask& ask = *static_cast<Ask*>(p); ask.answer = ask.find(ask.desktop, ask.filter) != nullptr; }, &a);
    return a.answer;
}

} // namespace cucu::service
