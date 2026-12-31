// The waiting jobs of the MixConsole History (mixer_jobs.h).
#include <array>
#include <iterator>
#include <string>
#include <utility>
#include <vector>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "mixer_jobs.h"
#include "service_checks.h"
#include "symbols.h"

namespace cucu::mixer_jobs {

namespace {

constexpr char kListener[] = ".?AVTrackedCallListener@MixerHistory@Steinberg@@";

struct {
    void* (__fastcall* listener)() = nullptr;
    void* (__fastcall* makeMessage)(void*, const char*) = nullptr;
    void  (__fastcall* endMessage)(void*) = nullptr;
    int32_t begin = 0, end = 0, notify = 0;
    uintptr_t vtable = 0;
    int state = 0;      // 1 can be used, -1 cannot
} a;

bool bind(std::string& why)
{
    const char* syms[] = { "MixerHistory::TrackedCallListener::instance", "MixerHistory::TrackedCallListener::notify", "FMessage::ctor", "FMessage::dtor" };
    if (!sym::allResolved(syms, std::size(syms), why)) { why = "missing symbols: " + why; return false; }
    a.listener = sym::fn<void* (__fastcall*)()>(syms[0]);
    a.makeMessage = sym::fn<void* (__fastcall*)(void*, const char*)>(syms[2]);
    a.endMessage = sym::fn<void (__fastcall*)(void*)>(syms[3]);
    if (!service::requireOff("Tracker.queueBegin", a.begin, why) || !service::requireOff("Tracker.queueEnd", a.end, why) ||
        !service::requireOff("CmObject.vslot.notify", a.notify, why)) return false;
    a.vtable = hooks::vtablesOf(std::vector<std::pair<std::string, uint32_t>>{ { kListener, 0u } }).front();
    if (!service::checkVtable(a.vtable, a.notify, "TrackedCallListener", why)) return false;
    uintptr_t inSlot = 0;
    const auto code = [](uintptr_t at, uint8_t (&out)[5]) { return hooks::safeCopy(reinterpret_cast<const void*>(at), out, sizeof out); };
    if (!hooks::safeCopy(reinterpret_cast<const uintptr_t*>(a.vtable) + a.notify, &inSlot, sizeof inSlot) || !service::leadsTo(inSlot, sym::get(syms[1]), code)) {
        why = "the slot of TrackedCallListener is not its notify";
        return false;
    }
    return true;
}

bool waits(void* listener) { return cb::at<uintptr_t>(listener, a.begin) != cb::at<uintptr_t>(listener, a.end); }

} // namespace

bool resolve(std::string& why)
{
    if (!a.state) a.state = bind(why) ? 1 : -1;
    else if (a.state < 0) why = "the jobs of the MixConsole History cannot be reached on this build";
    return a.state > 0;
}

bool runWaiting()
{
    void* listener = a.state > 0 ? a.listener() : nullptr;
    if (!listener || cb::at<uintptr_t>(listener, 0) != a.vtable || !waits(listener)) return true;
    std::array<void*, 16> message{};        // more than an FMessage takes
    a.makeMessage(message.data(), "Idle");
    cb::vcall<int32_t>(listener, a.notify, static_cast<void*>(message.data()));
    a.endMessage(message.data());
    const bool done = !waits(listener);
    CU_LOGD("MixConsole History: the waiting jobs %s", done ? "ran before a track may go" : "could not run yet");
    return done;
}

} // namespace cucu::mixer_jobs
