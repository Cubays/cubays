// Cubase takes the setting from the value itself: when an edit begins, when it ends, and once more when the audio thread takes the
// change out of the plug-in's ring (0x2063570). A modulator is held off only from the block after the begin, so an edit within one
// UI turn is overtaken now and then, and the setting becomes a value the modulator had just made. And in every
// block the audio threads put back the setting they have just read: one of them can overtake a new one, also that of a new
// connection. So what was written is put there again right after the edit, and until it has stayed for some ticks.
//
// Every setting reaches Cubase's store through one queue (RootValueChange), written for one writer: the audio threads put the setting
// of each modulated value in, in every block, and the UI thread its edits. Two at the same moment leave an entry with the key of
// one value and the number of the other, and a fader jumps to where another one stands. guardQueue lets one in at a time, and leaves out
// what an audio thread puts in when it is the setting already: at rest nothing is written. An old one can still land behind a new one when
// a block has read it just before the edit and puts it in just after: microseconds instead of the time until the change is published.
#include "modulated_setting.h"
#include <windows.h>
#include <algorithm>
#include <map>
#include <utility>
#include <vector>
#include "hooks.h"
#include "log.h"
#include "modulated_setting_logic.h"
#include "runtime.h"
#include "service_checks.h"
#include "service_plugins_internal.h"
#include "symbols.h"

namespace cucu::modulated_setting {

namespace {

constexpr int kMaxTicks = 30;   // about 1 s: without audio nothing takes the change out of the ring
constexpr int kHeldTicks = 5;

struct Waiting { cb::ModParam at; double v; int ticks; int held; };
std::vector<Waiting>                          g_waiting;
std::map<std::pair<void*, uint32_t>, double>  g_written;    // the last value of each open edit
int                                           g_ticker = 0;

using PushFn = uint64_t (__fastcall*)(void* queue, const void* change);
PushFn     g_push = nullptr;
OneAtATime g_pushing{ 1000 };     // inside are 32 bytes to copy
uint64_t __fastcall hkPush(void* queue, const void* change) { return g_pushing.run([&] { return g_push(queue, change); }); }

using OfferFn = void (__fastcall*)(void* service, void* controller, const cb::ModParam* p, double v);
OfferFn g_offer = nullptr;
DWORD   g_ui = 0;
int     g_getSetting = 0;
void __fastcall hkOffer(void* service, void* controller, const cb::ModParam* p, double v)
{
    double now = 0;
    if (GetCurrentThreadId() != g_ui && cb::vcall<uint8_t>(service, g_getSetting, controller, p, &now) == 1 && now == v) return;
    g_offer(service, controller, p, v);
}

// True: nothing more to wait for.
bool settle(Waiting& w)
{
    void* effect = service::plugins_internal::resolveDeviceById(static_cast<uint64_t>(w.at.device));
    void* value = effect ? cb::vcall<void*>(effect, sym::off("PDeviceNode.vslot.getValueByTag"), w.at.tag) : nullptr;
    if (!value || cb::vcall<uint8_t>(value, sym::off("BindingValue.vslot.isEditing"))) return true;     // in the user's hand by now
    double now = 0;
    if (cb::modRootValue(effect, w.at, &now) != 1) return true;
    const bool waits = cb::isTypeOfCached(effect, "VstCtrlInternalEffect") && !service::plugins_internal::changesDelivered(effect);
    w.held = now == w.v && !waits ? w.held + 1 : 0;
    if (w.held >= kHeldTicks) return true;
    cb::modSetRootValue(effect, w.at, w.v);
    return ++w.ticks >= kMaxTicks;
}

void tick()
{
    for (size_t i = 0; i < g_waiting.size();) {
        bool done = true;   // also after a fault
        struct Ctx { Waiting& w; bool& done; } ctx{ g_waiting[i], done };
        service::runGuarded([](void* p) { auto& c = *static_cast<Ctx*>(p); c.done = settle(c.w); }, &ctx);
        if (done) g_waiting.erase(g_waiting.begin() + (ptrdiff_t)i);
        else ++i;
    }
    if (g_waiting.empty()) stop();
}

} // namespace

void keep(void* effect, const cb::ModParam& p, double v)
{
    std::erase_if(g_waiting, [&](const Waiting& w) { return same(w.at, p); });
    double now = 0;
    if (cb::modRootValue(effect, p, &now) != 1) return;      // no modulator moves it
    cb::modSetRootValue(effect, p, v);
    if (sym::off("VstCtrlInternalEffect.changesWrite") <= 0 || sym::off("VstCtrlInternalEffect.changesRead") <= 0) return;
    g_waiting.push_back({ p, v, 0, 0 });
    if (!g_ticker) g_ticker = addTicker(&tick, "modulated settings");
}

void performed(void* effect, uint32_t paramId, double v) { g_written[{ effect, paramId }] = v; }

void ended(void* effect, uint32_t paramId)
{
    const auto it = g_written.find({ effect, paramId });
    if (it == g_written.end()) return;
    const double v = it->second;
    g_written.erase(it);
    uint64_t id = 0;
    if (cb::deviceInstanceId(effect, &id)) keep(effect, { static_cast<int64_t>(id), static_cast<int32_t>(paramId) + cb::vstParamTagBase(), 0 }, v);
}

void written(void* value, double v)
{
    void* effect = value ? cb::at<void*>(value, sym::off("BindingValue.owner")) : nullptr;
    uint64_t id = 0;
    if (effect && cb::deviceInstanceId(effect, &id)) keep(effect, { static_cast<int64_t>(id), cb::at<int32_t>(value, sym::off("BindingValue.tag")), 0 }, v);
}

int read(void* device, const cb::ModParam& p, double* out)
{
    const auto w = std::find_if(g_waiting.begin(), g_waiting.end(), [&](const Waiting& x) { return same(x.at, p); });
    const int r = cb::modRootValue(device, p, out);
    if (r == 1 && w != g_waiting.end()) *out = w->v;
    return r;
}

void guardQueue()
{
    g_ui = GetCurrentThreadId();
    g_getSetting = sym::off("ModService.vslot.getRootValue");
    const uintptr_t push = sym::get("Modulators::pushSetting"), offer = sym::get("Modulators::offerSetting");
    if (!cb::modConnectionsAvailable() || g_getSetting <= 0 || !push || !offer) {
        CU_LOGW("modulated settings: Cubase's queue is not guarded, a modulated value can take the setting of another one");
        return;
    }
    hooks::install(push, reinterpret_cast<void*>(&hkPush), reinterpret_cast<void**>(&g_push), "Modulators::pushSetting");
    hooks::install(offer, reinterpret_cast<void*>(&hkOffer), reinterpret_cast<void**>(&g_offer), "Modulators::offerSetting");
}

void stop()
{
    if (g_ticker) removeTicker(g_ticker);
    g_ticker = 0;
    g_waiting.clear();
}

} // namespace cucu::modulated_setting
