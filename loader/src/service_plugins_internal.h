#pragma once
// Internal C++ helpers shared between service_plugins.cpp and service_mixer_history.cpp.
// Both services can initialize independently in either order; resolveSharedPrereqs() verifies
// every shared symbol, offset, and RTTI vtable once.
#include <cstdint>
#include <string>
#include <cubays/service_plugins.h>

namespace cucu::service::plugins_internal {

bool  resolveSharedPrereqs(std::string& whyOut);
void* activeMixerChannelsNode();
void* rackSynthFolder();
// The channel of the slot's first active output; with `only`, that channel if it is one of its active outputs.
void* findActiveRackOutputChannel(void* synthSlot, void* only = nullptr);
void* resolveDeviceById(uint64_t instanceId);
bool  isUnderNode(void* node, void* ancestor);

// Returns CuPluginDeviceKind (CU_PDEV_RACK_INSTRUMENT regardless of rackOutputActive, setting *rackOutActive).
int   classifyDevice(void* dev, int* rackOutActive = nullptr, void* channelsNode = nullptr);
// True iff dev is a VstCtrlEffect whose parent ASynthSlot is currently inside ASynthSlot::setFx on this thread.
bool  isDevInSynthSetFx(void* dev);
// The instrument on a mixer channel: the one in a VstInstrumentChannel, or the F11 rack instrument that has `channel` as an
// active output. channelOfDevice is the way back (also for a module of the strip, the EQ and the Pre section). nullptr: none.
void* instrumentOfChannel(void* channel);
void* channelOfDevice(void* dev);
// Both interfaces of a live VstCtrlInternalEffect, checked to be readable (`comp` / `ec` borrowed).
bool  pluginInterfaces(void* dev, void** comp, void** ec);
uint32_t paramTagBase();
// Cubase's own value of the device parameter with `tag`: PDeviceNode::getValueByTag, then IValue::getNormalized, as
// pickAutomatableParam reads it. False: there is none, or it is not that parameter's. Call it under SEH.
bool  hostValue(void* dev, int32_t tag, float* out);
// Gives the plug-in's processor the state it has.
bool  rewriteProcessorState(void* dev);
// No change of a parameter waits for the plug-in's processor (the ring of 0x207FCD0 is empty).
bool  changesDelivered(void* effect);

// service_eq_wake.cpp: a channel EQ that was off can stay silent until it is woken. Call `off` and `edited` under SEH.
namespace eq_wake {
bool off(void* eq);                    // none of its bands is on
void edited(CuDeviceId id, void* eq);  // after an edit of an EQ that was off
bool waiting();                        // one that was switched on may not sound yet (3 s at most)
void stop();                           // shutdown
} // namespace eq_wake

// service_plugins_params.cpp: the functions appended in 1.3.0, in table order, and their part of the service's lifecycle.
namespace params {
CuDeviceId instrumentOfTrack(CuTrack t);
CuTrack trackOfDevice(CuDeviceId id);
int  deviceName(CuDeviceId id, char* buf, int cap);
int  paramCount(CuDeviceId id);
int  paramInfo(CuDeviceId id, int index, CuPluginParamDesc* out);
int  paramGeneration(CuDeviceId id);
int  paramGet(CuDeviceId id, uint32_t paramId, double* out);
int  paramToText(CuDeviceId id, uint32_t paramId, double normalized, char* buf, int cap);
int  paramFromText(CuDeviceId id, uint32_t paramId, const char* textUtf8, double* out);
int  paramModulated(CuDeviceId id, uint32_t paramId, double* rootOut);
int  automationState(CuDeviceId id, CuPluginAutomation* out);
int  paramBeginEdit(const CuHost* self, CuDeviceId id, uint32_t paramId);
int  paramPerformEdit(const CuHost* self, CuDeviceId id, uint32_t paramId, double normalized);
int  paramEndEdit(const CuHost* self, CuDeviceId id, uint32_t paramId);
int  paramHostValue(CuDeviceId id, uint32_t paramId, double* out);
int  paramByName(CuDeviceId id, const char* name, uint32_t* paramId);
int  paramToPlain(CuDeviceId id, uint32_t paramId, double normalized, double* out);
int  paramFromPlain(CuDeviceId id, uint32_t paramId, double plain, double* out);

void onRestart(void* effect, int32_t flags);   // any thread, before the plug-in's restartComponent reaches Cubase
void endEditsOf(const std::string& owner);     // mod unload: ends the gestures it left open
void endAllEdits();                            // shutdown
} // namespace params

} // namespace cucu::service::plugins_internal
