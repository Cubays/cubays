#pragma once
// Internal C++ helpers shared between service_plugins.cpp and service_mixer_history.cpp.
// Both services can initialize independently in either order; resolveSharedPrereqs() verifies
// every shared symbol, offset, and RTTI vtable once.
#include <cstdint>
#include <string>

namespace cucu::service::plugins_internal {

bool  resolveSharedPrereqs(std::string& whyOut);
void* activeMixerChannelsNode();
void* rackSynthFolder();
void* findActiveRackOutputChannel(void* synthSlot);
void* resolveDeviceById(uint64_t instanceId);
bool  isUnderNode(void* node, void* ancestor);

// Returns CuPluginDeviceKind (CU_PDEV_RACK_INSTRUMENT regardless of rackOutputActive, setting *rackOutActive).
int   classifyDevice(void* dev, int* rackOutActive = nullptr, void* channelsNode = nullptr);
// True iff dev is a VstCtrlEffect whose parent ASynthSlot is currently inside ASynthSlot::setFx on this thread.
bool  isDevInSynthSetFx(void* dev);

} // namespace cucu::service::plugins_internal
