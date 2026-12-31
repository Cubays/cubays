// The number belongs to the project object (MRoot), not to its address or its file: every document Cubase opens has its own
// MRoot from its first moment to its last, whatever file it is saved to. ~MRoot sends kDestroyed to its dependents before the
// memory is free, so a listener on it hears the end of a project before another one can get the address, also when nothing
// looks in between. No listener, no number: without it an address says nothing.
#include <windows.h>
#include <atomic>
#include <map>
#include "pluginterfaces/base/iupdatehandler.h"
#include "com.h"
#include "cubase.h"
#include "log.h"
#include "projectkey.h"

namespace cucu::projectkey {

namespace {

using namespace Steinberg;

// The listener on one project. Never freed or used for another project: Cubase holds it without a reference and may still
// have it in a dispatch after it was detached. update() can come on any thread.
class Watch final : public IDependent {
public:
    explicit Watch(uint64_t key) : key_(key) {}
    uint64_t key() const { return key_; }
    bool ended() const { return ended_.load(std::memory_order_acquire); }

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (iidEq(iid, FUnknown_iid) || iidEq(iid, IDependent_iid)) { *obj = static_cast<IDependent*>(this); return kResultOk; }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    void PLUGIN_API update(FUnknown* changed, int32 message) override
    {
        if (message != kDestroyed && message != kWillDestroy) return;
        ended_.store(true, std::memory_order_release);
        if (message != kDestroyed) return;
        cb::removeDependentSafe(this);
        cb::cancelDeferredUpdates(changed);     // see cubase.h: nothing queued may outlive the project
    }

private:
    const uint64_t key_;                        // 0: Cubase refused the listener
    std::atomic<bool> ended_{ false };
};

std::map<void*, Watch*> g_watches;              // the last project seen at each address
uint64_t g_last = 0;
bool g_stopped = false;

} // namespace

uint64_t of(void* root)
{
    if (!root || g_stopped || !cb::dependentsDetachable()) return 0;
    Watch*& w = g_watches[root];
    if (w && !w->ended()) return w->key();
    // One that is closing has left the list and may have sent its kDestroyed already: a listener would wait for ever.
    if (!cb::projectOpen(root)) return 0;
    if (w) cb::removeDependentSafe(w);          // told kWillDestroy only: still registered, and the map forgets it here
    w = new Watch(g_last + 1);
    if (!cb::addDependent(root, w)) {
        cb::removeDependentSafe(w);
        w = new Watch(0);                       // asked once per address
        CU_LOGW("project key: no listener on project %p, it gets no number", root);
        return 0;
    }
    ++g_last;
    CU_LOGD("project key: project %p is number %llu", root, (unsigned long long)g_last);
    return g_last;
}

void stop()
{
    g_stopped = true;
    for (const auto& [root, w] : g_watches) {
        if (!w || !w->key()) continue;                      // no listener there, so nothing is known about the address
        // ~MRoot sends kDestroyed before anything else, so a project whose end was not told is alive, also a closed one that
        // Cubase has not freed yet. Its queued updates must go with the listener (see cubase.h). One that was told is not touched.
        if (w->ended()) cb::removeDependentSafe(w);
        else cb::removeDependentAlive(root, w);
    }
}

} // namespace cucu::projectkey
