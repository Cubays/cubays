// Core service "cubays.exp.chain": what a write leaves in the MixConsole History. The tracker of
// cubays.exp.mixer_history says which changes Cubase has not made an entry of yet, so a write joins none of the owner's; its
// gate keeps a load's values out.
#include <string>
#include <cubays/service_mixer_history.h>
#include "cubase.h"
#include "log.h"
#include "service_abi_logic.h"
#include "service_chain_api.h"

namespace cucu::service::chain_api {

using namespace chain::logic;

namespace {

CuDeviceId g_keptOut[2]{};             // UI thread: the devices whose values are not to be noted
Ours&      g_ours = *new Ours;         // UI thread: how the last write left the tracker; lives until OS exit

int denyValues(void*, const CuMixerGateArgs* args, CuMixerGateCtx*)
{
    const bool kept = args->deviceId && (args->deviceId == g_keptOut[0] || args->deviceId == g_keptOut[1]);
    return kept || args->inSynthSetFx ? CU_MH_DENY : CU_MH_PASS;
}

// `token` and the devices are given back also when a fault passes through.
void runKeptOut(const CuMixerHistoryApi* mh, const CuHost* self, int token, void (*fn)(void*), void* ctx)
{
    __try { fn(ctx); }
    __finally
    {
        g_keptOut[0] = g_keptOut[1] = 0;
        if (token) mh->unsubscribe(self, token);
    }
}

Noted notedNow(const CuMixerHistoryApi* mh)
{
    CuMixerTrackerState st{};
    st.structSize = sizeof st;
    Noted n;
    n.known = mh && mh->trackerState(&st);
    if (!n.known) return n;
    bool empty = false;
    n.structural = st.hasPendingStructural && !(guarded("history", 0, [&] { empty = chain_internal::emptySlotChange(); }) && empty);
    n.values = st.pendingCount + st.stagedCount;
    n.lastChange = st.lastChangeSec;
    n.hasClock = st.hasHostClock != 0;
    n.now = st.hostClockSec;
    n.project = st.projectToken;
    return n;
}

} // namespace

int entryFree(const CuHost* self, const std::string& owner)
{
    const CuMixerHistoryApi* mh = cuGetMixerHistoryApi(self);
    return entryRefusal(mh != nullptr, notedNow(mh), g_ours, owner);
}

void beginEntry(const CuHost* self, const std::string& owner)
{
    const CuMixerHistoryApi* mh = cuGetMixerHistoryApi(self);
    const Noted before = notedNow(mh);
    g_ours.jammed = stuck(before) || (g_ours.jammed && mine(before, g_ours, owner));
    if (mh) mh->resetMergeWindow();   // else Cubase puts a change of the same values within 10 s into the entry before
}

int32_t endEntry(const CuHost* self, const std::string& owner, bool plugin)
{
    g_ours.owner = owner;
    g_ours.left = notedNow(cuGetMixerHistoryApi(self));
    return entryLeft(g_ours, plugin);
}

void keepOut(CuDeviceId dev) { g_keptOut[g_keptOut[0] ? 1 : 0] = dev; }

void withoutValues(const CuHost* self, void (*fn)(void*), void* ctx)
{
    const CuMixerHistoryApi* mh = cuGetMixerHistoryApi(self);
    CuMixerHistoryCallbacks cbs{};
    cbs.structSize = sizeof cbs;
    cbs.flags = CU_MH_FLAG_GATE_VALUES_ONLY;
    cbs.onGate = denyValues;
    const int token = mh ? mh->subscribe(self, &cbs, nullptr) : 0;
    if (!token) CU_LOGW("chain: no MixConsole History service: the restored state can leave an entry of its own");
    runKeptOut(mh, self, token, fn, ctx);
}

int mixHistory(const CuHost* self, CuChainHistory* out)
{
    std::string owner;
    if (!onUiThread() || !abi::sizeOk(out, kHistoryV1) || !liveHostId(self, owner)) return CU_CHAIN_BAD_ARG;
    if (!cb::activeRoot()) return CU_CHAIN_OTHER_PROJECT;
    chain_internal::HistoryTop top;
    bool read = false;
    if (!guarded("history", 0, [&] { read = chain_internal::historyTop(top); }) || !read) return CU_CHAIN_UNKNOWN;
    CuChainHistory h{};
    h.pending = onItsWay(cuGetMixerHistoryApi(self) != nullptr, notedNow(cuGetMixerHistoryApi(self)));
    h.undoEntry = top.undo;
    h.redoEntry = top.redo;
    abi::copyUtf8Z(h.undoTitleUtf8, sizeof h.undoTitleUtf8, top.undoTitle);
    abi::copyUtf8Z(h.redoTitleUtf8, sizeof h.redoTitleUtf8, top.redoTitle);
    abi::copyOut(out, h);
    return CU_CHAIN_OK;
}

} // namespace cucu::service::chain_api
