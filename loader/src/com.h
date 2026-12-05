#pragma once
// Small helpers for implementing Steinberg FUnknown objects without the VST SDK base library.
#include <atomic>
#include <cstring>
#include "pluginterfaces/base/funknown.h"

namespace cucu {

inline bool iidEq(const Steinberg::TUID a, const Steinberg::TUID b) { return memcmp(a, b, sizeof(Steinberg::TUID)) == 0; }

// Build a TUID from the usual {xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx} spelling,
// matching how Steinberg stores FUIDs on Windows (COM byte order).
struct Guid {
    Steinberg::TUID t;
    constexpr Guid(uint32_t l1, uint16_t w1, uint16_t w2, uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3,
                   uint8_t b4, uint8_t b5, uint8_t b6, uint8_t b7)
        : t{ (char)(l1 & 0xFF), (char)((l1 >> 8) & 0xFF), (char)((l1 >> 16) & 0xFF), (char)(l1 >> 24),
             (char)(w1 & 0xFF), (char)(w1 >> 8), (char)(w2 & 0xFF), (char)(w2 >> 8),
             (char)b0, (char)b1, (char)b2, (char)b3, (char)b4, (char)b5, (char)b6, (char)b7 } {}
};

class RefCounted {
public:
    Steinberg::uint32 addRefImpl() { return ++refs_; }
    Steinberg::uint32 releaseImpl()
    {
        auto r = --refs_;
        if (r == 0) destroy();
        return r;
    }
protected:
    virtual ~RefCounted() = default;
    virtual void destroy() { delete this; }
    std::atomic<Steinberg::uint32> refs_{ 1 };
};

} // namespace cucu
