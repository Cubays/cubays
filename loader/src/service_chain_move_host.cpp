// Core service "cubays.exp.chain": Cubase's own move of a plug-in between two insert slots of a channel, the one dragging in
// the MixConsole ends in (service_chain_internal.h).
#include <utility>
#include "cubase.h"
#include "service_chain_internal.h"
#include "service_checks.h"
#include "symbols.h"

namespace cucu::service::chain_internal {

namespace {

// bool (ASlotFolder* target, ASlotFolder* source, ASlot* from, ASlot* to, bool copy, bool replace, const FUID* newPlugin,
// preset): with two slots of one folder, no copy and no replace it is "put it here".
using MoveFn = uint8_t (__fastcall*)(void*, void*, void*, void*, uint8_t, uint8_t, void*, void*);

struct {
    MoveFn  move = nullptr;
    int32_t offInserts = 0, offPosition = 0, vsPreFader = 0;
    int32_t vsRead = 0, vsSetRead = 0, vsWrite = 0, vsSetWrite = 0;
} a;

void* folderOf(const Channel& ch)
{
    void* folder = ch.midi ? nullptr : cb::at(ch.dev, a.offInserts);
    return folder && cb::guard(folder, "ASlotFolder") ? folder : nullptr;
}

} // namespace

bool resolveMove(std::string& why)
{
    a.move = sym::fn<MoveFn>("ASlotFolder::moveSlot");
    if (!a.move) { why = "missing symbol ASlotFolder::moveSlot"; return false; }
    const std::pair<const char*, int32_t*> offs[] = {
        { "VSTChannel.inserts", &a.offInserts }, { "ASlotFolder.position", &a.offPosition }, { "SlotPosition.vslot.preFader", &a.vsPreFader },
        { "PDeviceNode.vslot.automationRead", &a.vsRead }, { "PDeviceNode.vslot.setAutomationRead", &a.vsSetRead },
        { "PDeviceNode.vslot.automationWrite", &a.vsWrite }, { "PDeviceNode.vslot.setAutomationWrite", &a.vsSetWrite },
    };
    for (const auto& [name, dst] : offs)
        if (!requireOff(name, *dst, why)) return false;
    const char* plugin = ".?AVVstCtrlInternalEffect@Steinberg@@";
    return checkSlots({ { plugin, 0, a.vsRead, "PDeviceNode::automationRead" }, { plugin, 0, a.vsSetRead, "VstCtrlInternalEffect::setAutomationRead" },
                        { plugin, 0, a.vsWrite, "PDeviceNode::automationWrite" }, { plugin, 0, a.vsSetWrite, "VstCtrlInternalEffect::setAutomationWrite" } }, why);
}

AutomationSwitches automationOf(void* plugin)
{
    AutomationSwitches s;
    if (!plugin || !cb::isTypeOfCached(plugin, "VstCtrlInternalEffect")) return s;
    s.read = cb::vcall<uint8_t>(plugin, a.vsRead) != 0;
    s.write = cb::vcall<uint8_t>(plugin, a.vsWrite) != 0;
    return s;
}

void setAutomation(void* plugin, AutomationSwitches to)
{
    if (!plugin || !cb::isTypeOfCached(plugin, "VstCtrlInternalEffect")) return;
    const auto set = [&](int32_t slot, bool on) { cb::vcall<void>(plugin, slot, static_cast<uint8_t>(on), static_cast<uint8_t>(0)); };
    if (automationOf(plugin).read != to.read) set(a.vsSetRead, to.read);
    if (automationOf(plugin).write != to.write) set(a.vsSetWrite, to.write);
}

int32_t preFaderSlots(const Channel& ch)
{
    void* folder = folderOf(ch);
    return folder ? cb::vcall<int32_t>(static_cast<char*>(folder) + a.offPosition, a.vsPreFader) : 0;
}

void movePlugin(const Channel& ch, void* from, void* to)
{
    if (void* folder = folderOf(ch)) a.move(folder, folder, from, to, 0, 0, nullptr, nullptr);
}

} // namespace cucu::service::chain_internal
