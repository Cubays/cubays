// Core service "cubays.exp.chain": the order of a channel's inserts. A plug-in is really moved, so everything that hangs on
// it stays; what one move does to the others, and which moves lead to an order, is in service_chain_move_logic.h.
#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>
#include "cubase.h"
#include "log.h"
#include "service_abi_logic.h"
#include "service_chain_api.h"
#include "service_chain_move_logic.h"

namespace cucu::service::chain_api {

using namespace chain::logic;
namespace ci = chain_internal;

namespace {

constexpr size_t kMovedV1 = offsetof(CuChainMoved, crossedFader) + sizeof(int32_t);

bool readRack(CuDeviceId id, const Channel& ch, Rack& rack)
{
    rack.clear();
    return guarded("inserts", id, [&] { for (void* slot : cb::insertSlots(ch.dev)) rack.push_back(idOf(cb::slotDevice(slot))); });
}

// Read and Write of every plug-in: Cubase's move switches them off for the ones it moves, and a curve does nothing without Read.
using Automation = std::vector<std::pair<CuDeviceId, ci::AutomationSwitches>>;

Automation automationNow(const Channel& ch)
{
    Automation all;
    for (void* slot : cb::insertSlots(ch.dev))
        if (void* plugin = cb::slotDevice(slot)) all.emplace_back(idOf(plugin), ci::automationOf(plugin));
    return all;
}

void putAutomationBack(const Channel& ch, const Automation& before)
{
    for (void* slot : cb::insertSlots(ch.dev)) {
        void* plugin = cb::slotDevice(slot);
        const auto was = std::find_if(before.begin(), before.end(), [&](const auto& b) { return plugin && b.first == idOf(plugin); });
        if (was != before.end()) ci::setAutomation(plugin, was->second);
    }
}

struct Job {
    CuDeviceId                   channel;
    const std::vector<SlotMove>& moves;
};

// The slots looked up anew for every move: a plug-in whose window opens again can run a message loop.
void runMoves(void* ctx)
{
    const Job& j = *static_cast<const Job*>(ctx);
    Channel first;
    Automation automation;
    if (channelById(j.channel, first) || !guarded("automation", j.channel, [&] { automation = automationNow(first); })) return;
    for (const SlotMove& m : j.moves) {
        Channel ch;
        void* from = nullptr;
        void* to = nullptr;
        if (channelById(j.channel, ch) || !guarded("slot", j.channel, [&] { from = ci::slotOf(ch, m.from); to = ci::slotOf(ch, m.to); }) || !from || !to) return;
        ci::movePlugin(ch, from, to);
    }
    Channel ch;
    if (!channelById(j.channel, ch)) putAutomationBack(ch, automation);
}

// Whether the moves can be made now. A deactivated slot takes nothing, and its state belongs to the slot, not to its plug-in.
int canMove(const CuHost* self, const std::string& owner, CuDeviceId id, const Channel& ch, Rack rack, const std::vector<SlotMove>& moves)
{
    if (int r = ready()) return r;
    std::vector<int32_t> touched;
    for (const SlotMove& m : moves) {
        const Rack next = afterMove(rack, m.from, m.to);
        for (size_t i = 0; i < rack.size(); ++i) if (next[i] != rack[i]) touched.push_back(static_cast<int32_t>(i));
        rack = next;
    }
    bool ice = false, off = false;
    const bool ok = guarded("freeze", id, [&] {
        ice = ci::frozen(ch);
        for (int32_t i : touched) {
            void* slot = ci::slotOf(ch, i);
            off = off || !slot || ci::deactivated(ch, slot);
        }
    });
    if (!ok) return CU_CHAIN_UNKNOWN;
    if (int r = slotRefusal(ice, off)) return r;
    return entryFree(self, owner);
}

int32_t crossed(const Rack& before, const Rack& now, int32_t preFader)
{
    int32_t n = 0;
    for (size_t i = 0; i < before.size(); ++i) {
        const auto at = std::find(now.begin(), now.end(), before[i]);
        if (before[i] && at != now.end()) n += (static_cast<int32_t>(i) < preFader) != (at - now.begin() < preFader);
    }
    return n;
}

// Makes the moves and says what became of them.
int moveAll(const CuHost* self, const std::string& owner, CuDeviceId id, const Channel& ch, Rack& rack, const std::vector<SlotMove>& moves, uint32_t flags,
            CuChainMoved& res)
{
    if (moves.empty()) return CU_CHAIN_OK;
    if (int r = canMove(self, owner, id, ch, rack, moves)) return r;
    if (flags & CU_CHAIN_CHECK_ONLY) return CU_CHAIN_OK;
    int32_t preFader = 0;
    if (!guarded("fader position", id, [&] { preFader = ci::preFaderSlots(ch); })) return CU_CHAIN_UNKNOWN;
    Rack wanted = rack;
    for (const SlotMove& m : moves) wanted = afterMove(wanted, m.from, m.to);

    beginEntry(self, owner);
    Job j{ id, moves };
    change(runMoves, &j, /*loading=*/true);
    const int32_t entry = endEntry(self, owner, /*plugin=*/true);

    const Rack before = rack;
    Channel now;
    if (channelById(id, now) || !readRack(id, now, rack) || rack.size() != before.size()) return CU_CHAIN_CANNOT_TELL;
    if (rack != before) res.history = entry;
    res.crossedFader = crossed(before, rack, preFader);
    const int status = rack == wanted ? CU_CHAIN_OK : rack == before ? CU_CHAIN_UNCHANGED : CU_CHAIN_NOT_HELD;
    CU_LOGI("chain: %s made %zu moves between the inserts of channel %llu: %d", owner.c_str(), moves.size(), (unsigned long long)id, status);
    return status;
}

// The part both functions share, from the arguments to what the slots hold.
int target(const CuHost* self, CuDeviceId id, uint32_t flags, const CuChainMoved* out, std::string& owner, Channel& ch, Rack& rack)
{
    if (!onUiThread() || (out && !abi::sizeOk(out, kMovedV1)) || !liveHostId(self, owner) || (flags & ~static_cast<uint32_t>(CU_CHAIN_CHECK_ONLY)))
        return CU_CHAIN_BAD_ARG;
    if (int r = channelById(id, ch)) return r;
    if (ch.midi) return CU_CHAIN_NO_SLOT;
    return readRack(id, ch, rack) ? CU_CHAIN_OK : CU_CHAIN_UNKNOWN;
}

int32_t placeOf(const Rack& rack, CuDeviceId device)
{
    const auto at = std::find(rack.begin(), rack.end(), device);
    return device && at != rack.end() ? static_cast<int32_t>(at - rack.begin()) : -1;
}

} // namespace

int moveSlot(const CuHost* self, CuDeviceId id, int32_t from, int32_t to, CuDeviceId device, uint32_t flags, CuChainMoved* out)
{
    std::string owner;
    Channel ch;
    Rack rack;
    CuChainMoved res{};
    res.slot = -1;
    int status = target(self, id, flags, out, owner, ch, rack);
    if (status == CU_CHAIN_OK) {
        if (!isSlot(rack, from) || !isSlot(rack, to)) status = CU_CHAIN_NO_SLOT;
        else if (!device || rack[from] != device) status = CU_CHAIN_SLOT_CHANGED;
        else status = moveAll(self, owner, id, ch, rack, from == to ? std::vector<SlotMove>() : std::vector<SlotMove>{ { from, to } }, flags, res);
        res.slot = placeOf(rack, device);
    }
    if (out && abi::sizeOk(out, kMovedV1)) abi::copyOut(out, res);
    return status;
}

int orderSlots(const CuHost* self, CuDeviceId id, const CuDeviceId* devices, int32_t count, uint32_t flags, CuChainMoved* out)
{
    std::string owner;
    Channel ch;
    Rack rack;
    CuChainMoved res{};
    res.slot = -1;
    if (!devices || count < 0) return CU_CHAIN_BAD_ARG;
    int status = target(self, id, flags, out, owner, ch, rack);
    if (status == CU_CHAIN_OK) {
        if (count > static_cast<int32_t>(rack.size())) status = CU_CHAIN_NO_SLOT;
        else {
            Rack wanted(devices, devices + count);
            wanted.resize(rack.size(), 0);
            status = sameSet(rack, wanted) ? moveAll(self, owner, id, ch, rack, planMoves(rack, wanted), flags, res) : CU_CHAIN_SLOT_CHANGED;
            const auto differs = std::mismatch(rack.begin(), rack.end(), wanted.begin(), wanted.end()).first;
            if (differs != rack.end()) res.slot = static_cast<int32_t>(differs - rack.begin());
        }
    }
    if (out && abi::sizeOk(out, kMovedV1)) abi::copyOut(out, res);
    return status;
}

} // namespace cucu::service::chain_api
