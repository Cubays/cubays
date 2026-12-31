// Core service "cubays.exp.modifiers" v1 (sdk/include/cubays/service_modifiers.h): the function table and whether a write can start.
// Values and their order: service_modifiers_logic.h. Reading and writing in Cubase: service_modifiers_host.cpp. No
// step in the Edit History. Cubase manages the MixConsole History itself.
#include <cstddef>
#include <string>
#include <cubays/service_modifiers.h>
#include "log.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_arrange_internal.h"
#include "service_logic.h"
#include "service_modifiers_host.h"
#include "service_modifiers_logic.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::modifiers {
namespace {

constexpr size_t kModifiersV1 = sizeof(CuModifiers);

// Runs `f` with an active project; what it answers, or why it could not.
template <class F> int inProject(const char* what, F&& f)
{
    int answer = CU_MODIFIERS_FAULT;
    const bool ok = arrange::guarded([&] {
        arrange::Project project;
        answer = arrange::findProject(currentOwner(), project).ok() ? f() : CU_MODIFIERS_NO_PROJECT;
    });
    if (!ok) CU_LOGE("cubays.exp.modifiers: Cubase faulted in %s", what);
    return ok ? answer : CU_MODIFIERS_FAULT;
}

int get(CuTrack track, int32_t layer, CuModifiers* out)
{
    if (!onUiThread() || !abi::sizeOk(out, kModifiersV1)) return CU_MODIFIERS_BAD_ARG;
    return inProject("get", [&]() -> int {
        Owner o;
        CuModifiers now{};
        if (const int r = find(track, layer, o)) return r;
        read(o, now);
        abi::copyOut(out, now);
        return CU_MODIFIERS_OK;
    });
}

int set(const CuHost* self, CuTrack track, int32_t layer, const CuModifiers* want, uint32_t flags, CuModifiers* out)
{
    std::string mod;
    if (!onUiThread() || !abi::sizeOk(want, kModifiersV1) || (out && !abi::sizeOk(out, kModifiersV1)) || (flags & ~CU_MODIFIERS_CHECK_ONLY) || !liveHostId(self, mod))
        return CU_MODIFIERS_BAD_ARG;
    CuModifiers w{}, now{};
    abi::copyIn(want, kModifiersV1, w);
    Owner o;
    int status = inProject("set", [&]() -> int {
        if (const int r = find(track, layer, o)) return r;
        read(o, now);
        if (const int r = logic::check(w, o.layer)) return r;
        return canWrite() ? CU_MODIFIERS_OK : CU_MODIFIERS_BUSY;
    });
    const uint32_t todo = status == CU_MODIFIERS_OK && !(flags & CU_MODIFIERS_CHECK_ONLY) ? logic::differing(w, now) : 0;
    if (todo) {
        write(o, w, todo);
        status = inProject("set", [&]() -> int { read(o, now); return logic::differing(w, now) ? CU_MODIFIERS_NOT_HELD : CU_MODIFIERS_OK; });
        CU_LOGI("modifiers: %s set %#x of a track%s: %d", mod.c_str(), todo, o.layer ? " (a layer)" : "", status);
    }
    if (out && o.effect) abi::copyOut(out, now);
    return status;
}

const CuModifiersApi kApi = { CU_MODIFIERS_API_VERSION, sizeof(CuModifiersApi), 0, 0, get, set };

const void* init(std::string& why) { return arrange::resolveHost(why) && resolve(why) ? &kApi : nullptr; }

} // namespace
} // namespace cucu::service::modifiers

namespace cucu::service {

extern const Desc kModifiersService = {
    CU_SVC_MODIFIERS_NAME, CU_MODIFIERS_API_VERSION, true, modifiers::init, nullptr, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
