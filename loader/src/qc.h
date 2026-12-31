#pragma once
// The plug-in's own Quick Controls (VST Quick Controls / Focus QC / MIDI Remote share them): 8 slots per insert,
// read and edited through the effect's PPlugQuickControls node.
// Nothing is cached: every call resolves the node from the effect again. All calls: UI thread only.
// The mod-facing wrappers (model.cpp) hand in a live effect; learn is Cubays-side (no Cubase QCLearn: it would
// reopen Cubase's plug-in window and close the embed). The track's own Quick Controls (the Inspector's) are at the end.
#include <string>
#include <vector>
#include <cubays/cubays.h>
#include "tracks_logic.h"

namespace cucu::qc {

bool available();     // symbols trusted, layout verified, listeners can be detached

// Slots written to out[0..n) (n <= cap, 8 for a plug-in's QC), flags: bit 0 = "Get Default QCs from Plug-in" works.
// Returns n, or -1 when the insert has no QC node.
int  read(void* effect, CuQcSlot* out, int cap, int* flags);   // out[0].structSize = the caller's sizeof(CuQcSlot), also the stride
int  assign(void* effect, int slot, uint32_t paramId);   // 0, or -1 (also for a ParamID the plug-in does not have)
int  clear(void* effect, int slot);                      // 0 / -1
int  getDefaults(void* effect);                          // 0, 1 = the plug-in has no defaults, -1
int  removeAll(void* effect);                            // 0 / -1; no confirmation (the mod asks)

// The slot's destination, an IValue*, for its identity; nullptr when empty or not reached.
void* destination(void* effect, int slot);

// Learn: one session per insert; every parameter value of the effect gets a listener, a touch in the plug-in's GUI
// ("editing started") queues the ParamID. Each listener is detached when the session ends.
// `named`: what `handle` is, an insert of a watched track or the CuDeviceId of any plug-in of the project. A session of the
// second kind does not end when the user selects another track.
enum class Named { Insert, Device };
int  learnStart(void* effect, CuInsert handle, const std::string& owner, Named named = Named::Insert);   // 0 on, -1 failed
// A session belongs to the mod that started it (`owner`); two mods learning on one insert have a session each.
// One gesture is one touch: see kGestureMs in qc.cpp.
int  learnPoll(CuInsert handle, const std::string& owner, uint32_t* paramId, Named named = Named::Insert,
                double* before = nullptr);   // 1 hit, 0 none, -1 no session (it ended); before: its value when the session began
void learnStop(CuInsert handle, const std::string& owner, const char* why, Named named = Named::Insert);
void learnStopAll(CuInsert handle, const char* why);     // every mod's session on the insert (it is not live any more)
// Begins a gesture of the mod on a parameter (cb::effectParamEdit). Every one goes through here: its "editing started" is not a touch
// in ITS sessions, also in one that starts a moment later.
void beginOwnEdit(void* effect, const std::string& owner, uint32_t paramId);

void cleanupOwner(const std::string& id);                // mod unload / hot reload
void onProjectChanged();
void onTrackChanged();
void invalidateTrackCache(void* channel = nullptr);   // clears same-tick track QC node cache (channel teardown / project change)
void pruneLiveInserts(const std::vector<void*>& liveEffects);   // sessions of inserts not in the list end
void shutdown();

// ---- Track Quick Controls: the track's own 8 (the Inspector's section). The node (PQuickControls, the plug-in node's
// base class and layout) is the channel's child; it is resolved from the channel on every call, nothing is kept. The
// model hands in a live channel (VSTChannel) and decides when learn and gestures end. UI thread only.
bool trackAvailable();          // symbols trusted, kTrackQcSlotUses verified
bool trackLearnAvailable();     // ... and PQuickControls::selectSlot resolved
struct TrackInsert { CuInsert handle; void* effect; std::string name; };   // the track's live inserts
// Slots written to out[0..n) (n <= cap, 8); a slot that drives a parameter of one of `inserts` names it, one of the
// channel's own is named `channelName` (the track's name). flags: CU_TRACK_QC_FLAG_LEARNING. Returns n, or -1 when the
// node cannot be reached.
int  trackRead(void* channel, const std::string& channelName, const std::vector<TrackInsert>& inserts, CuTrackQcSlot* out,
               int cap, int* flags);
bool trackState(void* channel, tracks::QcState& out);             // what CU_EVENT_TRACK_QC_CHANGED compares; false: not reached
int  trackAssign(void* channel, int slot, void* effect, uint32_t paramId);   // 0, or -1 (also for a ParamID the plug-in does not have)
int  trackPoint(void* channel, int slot, void* value);           // any Binding::Value* of the channel; 0 / -1
int  trackClear(void* channel, int slot);                         // slot CU_TRACK_QC_ALL: every slot; 0 / -1
// The slot's destination (identity only, never called), nullptr when empty or not reached.
void* trackDestination(void* channel, int slot);
// A gesture on the slot's QuickControl<n> value (it forwards to the parameter it drives), as the Inspector's knob makes
// it: edit(true), setInt on Cubase's scale, edit(false). trackEditPerform and trackEditEnd act only while the slot still
// drives `dest` (the parameter the gesture began on). `owner`: as in beginOwnEdit. 0 / -1.
int  trackEditBegin(void* channel, int slot, const std::string& owner, void** dest);
int  trackEditPerform(void* channel, int slot, void* dest, double normalized);
int  trackEditEnd(void* channel, int slot, void* dest);
// Cubase's own learn on the node (its QCLearn value; the Inspector's Learn button): on with `slot` selected, or off.
int  trackLearn(void* channel, int slot, bool on);                // 0 / -1
// One of the Inspector's QC header values on the node (QCActive, QCReadAll, QCWriteAll, resetToDefault, active,
// supportSetDefaultFactoryQC: the caller has checked the name against tracks::qcHeaderCheck). Read (set = 0): *value is
// the value now; supportSetDefaultFactoryQC reads 0 on a track whose node does not answer it (an audio track), every
// other name -1 when it is not reached. Write: sets it and reads it back into *value; resetToDefault is refused (-1)
// unless supportSetDefaultFactoryQC is 1. 0 / -1.
int  trackHeader(void* channel, const char* name, int set, int32_t* value);

} // namespace cucu::qc
