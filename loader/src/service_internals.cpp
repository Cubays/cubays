// Core service "cubays.internals" v1 (sdk/include/cubays/service_internals.h): map trust, Cubase code / vtable checks
// and a guarded copy, and the enabling of a starting mod's hooks (hooks.cpp keeps those). Stateless, no hooks of its own:
// nothing to drop when a mod goes, nothing to stop at exit.
#include <windows.h>
#include <algorithm>
#include <cubays/service_internals.h>
#include "hooks.h"
#include "service_logic.h"
#include "symbols.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service {

namespace {

constexpr size_t kDefaultSlots = 1024;
constexpr size_t kMaxSlots = 4096;

// [a, a + n) inside the Cubase image's read-only data, where MSVC puts every vtable.
bool inRdata(uintptr_t a, size_t n)
{
    const auto& img = hooks::host();
    return img.rdataBegin && a >= img.rdataBegin && a < img.rdataEnd && n <= img.rdataEnd - a;
}

int svcSymbolsTrusted() { return sym::trusted() ? 1 : 0; }
const char* svcTrustNote() { return sym::trustNote().c_str(); }   // set once at start, never changed after
int svcIsCodeAddr(const void* a) { return hooks::isCodeAddr((uintptr_t)a) ? 1 : 0; }

size_t svcVtableSlotCount(const void* vtable, size_t maxSlots)
{
    uintptr_t vt = (uintptr_t)vtable;
    if (!vt || (vt & 7)) return 0;
    size_t cap = std::min(maxSlots ? maxSlots : kDefaultSlots, kMaxSlots);
    size_t n = 0;
    while (n < cap) {
        uintptr_t at = vt + 8 * n, fn = 0;
        if (!inRdata(at, 8) || !hooks::safeCopy((const void*)at, &fn, sizeof fn) || !hooks::isCodeAddr(fn)) break;
        ++n;
    }
    return n;
}

int svcVtableSlot(const void* object, uint32_t slot, void** fnOut)
{
    if (fnOut) *fnOut = nullptr;
    uintptr_t vt = 0, fn = 0;
    if (!object || slot >= kMaxSlots || !hooks::safeCopy(object, &vt, sizeof vt)) return 0;
    if (svcVtableSlotCount((const void*)vt, (size_t)slot + 1) <= slot) return 0;
    if (!hooks::safeCopy((const void*)(vt + 8 * (uintptr_t)slot), &fn, sizeof fn)) return 0;
    if (fnOut) *fnOut = (void*)fn;
    return 1;
}

int svcSafeCopy(const void* src, void* dst, size_t size)
{
    if (!size) return 1;
    if (!src || !dst) return 0;
    return hooks::safeCopy(src, dst, size) ? 1 : 0;
}

int svcEnableHooks(const CuHost* self)
{
    std::string id;
    return liveHostId(self, id) && hooks::enableStartHooks(id) ? 0 : -1;
}

const CuInternalsApi kTable = {
    CU_INTERNALS_API_VERSION, (uint32_t)sizeof(CuInternalsApi), 0, 0,
    svcSymbolsTrusted,
    svcTrustNote,
    svcIsCodeAddr,
    svcVtableSlotCount,
    svcVtableSlot,
    svcSafeCopy,
    svcEnableHooks,
};

const void* initInternals(std::string&) { return &kTable; }

} // namespace

// Reports trust itself, so it is there with an untrusted map too.
extern const Desc kInternalsService = {
    CU_SVC_INTERNALS_NAME, CU_INTERNALS_API_VERSION, false, initInternals, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
