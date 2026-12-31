// A channel EQ whose bands were all off when its project was opened, or when it last played, may not sound when a band goes on: its
// processor keeps passing the audio through until a block runs with its spectrum shown, or until it is given a state. So every
// time an edit of cubays.exp.plugins switches an EQ on, it gets its own state once more (service_plugins_params.cpp).
#include <algorithm>
#include <vector>
#include "cubase.h"
#include "log.h"
#include "runtime.h"
#include "service_channel_parts.h"
#include "service_checks.h"
#include "service_plugins_internal.h"
#include "symbols.h"

namespace cucu::service::plugins_internal {

bool changesDelivered(void* effect)
{
    return cb::at<int32_t>(effect, sym::off("VstCtrlInternalEffect.changesWrite")) == cb::at<int32_t>(effect, sym::off("VstCtrlInternalEffect.changesRead"));
}

namespace eq_wake {

namespace {

constexpr int kMinTicks = 10;   // a value that Cubase automates reaches the ring a moment after the edit
constexpr int kMaxTicks = 90;   // about 3 s: without audio nothing takes the values out of the ring

struct Waiting { CuDeviceId id; int ticks; bool delivered; };
std::vector<Waiting> g_waiting;
int                  g_ticker = 0;

// True: nothing more to wait for.
bool wake(Waiting& w)
{
    void* eq = resolveDeviceById(w.id);
    if (!eq || off(eq)) return true;
    const bool before = w.delivered;   // the processor may still be at work on what it was handed just now
    w.delivered = changesDelivered(eq);
    if (++w.ticks < kMinTicks || !before || !w.delivered) return false;
    if (!rewriteProcessorState(eq))
        CU_LOGW("plugins: the EQ %llu may stay silent, its state could not be written", (unsigned long long)w.id);
    return true;
}

void tick()
{
    for (size_t i = 0; i < g_waiting.size();) {
        bool done = true;   // also after a fault
        struct Ctx { Waiting& w; bool& done; } ctx{ g_waiting[i], done };
        runGuarded([](void* p) { auto& c = *static_cast<Ctx*>(p); c.done = wake(c.w); }, &ctx);
        if (done) g_waiting.erase(g_waiting.begin() + (ptrdiff_t)i);
        else ++i;
    }
    if (g_waiting.empty()) stop();
}

} // namespace

bool off(void* eq)
{
    void* active = channel_parts::namedValue(eq, "active");
    return active && cb::vcall<int32_t>(active, sym::off("BindingValue.vslot.getInt")) == 0;
}

void edited(CuDeviceId id, void* eq)
{
    if (off(eq) || sym::off("VstCtrlInternalEffect.changesWrite") <= 0 || sym::off("VstCtrlInternalEffect.changesRead") <= 0) return;
    std::erase_if(g_waiting, [&](const Waiting& w) { return w.id == id; });   // switched off and on again
    g_waiting.push_back({ id, 0, false });
    if (!g_ticker) g_ticker = addTicker(&tick, "plugins: EQ");
}

bool waiting()
{
    return std::any_of(g_waiting.begin(), g_waiting.end(), [](const Waiting& w) { return w.ticks < kMaxTicks; });
}

void stop()
{
    if (g_ticker) removeTicker(g_ticker);
    g_ticker = 0;
    g_waiting.clear();
}

} // namespace eq_wake
} // namespace cucu::service::plugins_internal
