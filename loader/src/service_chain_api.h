#pragma once
// The API files of core service "cubays.exp.chain". service_chain.cpp has the table and calls the others;
// service_chain_slots.cpp (plug-ins), service_chain_move.cpp (their order) and service_chain_sends.cpp (sends, output) use
// service_chain_history.cpp (MixConsole History), as do service_chain_strip.cpp (the channel strip) and service_chain_sidechain.cpp
// (side-chains) by one write of a switch, setSwitch. These and service_chain_midi.cpp (where a MIDI track plays) all use
// service_chain_gate.cpp (which channel, whether a write can start). UI thread.
#include <cstdint>
#include <string>
#include <cubays/service_chain.h>
#include "runtime.h"
#include "service_chain_internal.h"
#include "service_checks.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::chain_api {

using chain_internal::Channel;

// ---- service_chain_gate.cpp ----
// runGuarded, and the log says where it faulted.
bool runLogged(void (*fn)(void*), void* ctx, const char* what, CuDeviceId id);

// Reading from Cubase; false when it faulted.
template <class F> bool guarded(const char* what, CuDeviceId id, F f)
{
    return runLogged([](void* c) { (*static_cast<F*>(c))(); }, &f, what, id);
}

CuDeviceId idOf(void* dev);
// CU_CHAIN_OK with a live channel of the active project, or why not.
int channelById(CuDeviceId id, Channel& ch);

// A menu, a drop-down list or another popup is open: it keeps what it was opened for.
bool listOpen();
// Whether any write can start now: CU_CHAIN_OK, _DIALOG_OPEN, _BUSY or _UNKNOWN.
int freeNow();
// freeNow, and that Cubase does not record: for a plug-in and for a destination.
int ready();

// Runs `fn(ctx)` with Cubase's channel linking suspended. `loading`: the service answers BUSY meanwhile (a plug-in can run
// a message loop). All is as before afterwards, also when a fault passes through.
void change(void (*fn)(void*), void* ctx, bool loading);

// ---- service_chain_history.cpp ----
// Whether a write of `owner` makes an entry of its own now: CU_CHAIN_OK, _BUSY while Cubase has changes of someone else that
// it has not made an entry of, _UNKNOWN.
int entryFree(const CuHost* self, const std::string& owner);
// Around a write, after entryFree. endEntry: the CuChainHistoryKind of the write; `plugin`: a slot got or lost its plug-in,
// else values were written.
void    beginEntry(const CuHost* self, const std::string& owner);
int32_t endEntry(const CuHost* self, const std::string& owner, bool plugin);
// Runs `fn(ctx)` and keeps values out of the MixConsole History: those of an instrument slot that is loading, and those of
// the (at most two) devices `fn` names with keepOut.
void withoutValues(const CuHost* self, void (*fn)(void*), void* ctx);
void keepOut(CuDeviceId dev);
int  mixHistory(const CuHost* self, CuChainHistory* out);

// ---- service_chain_slots.cpp ----
void fill(const chain_internal::Plugin& p, CuChainPlugin& out);
void fill(const chain::logic::Dest& d, CuChainDest& out);   // service_chain_sends.cpp
int find(const char* textUtf8, uint32_t kinds, CuChainPlugin* out, int cap);
int plugin(const char* identity, CuChainPlugin* out);
int slotCount(CuDeviceId id, int32_t* hasInstrument);
int modulatorSlots(CuDeviceId id);
int slot(CuDeviceId id, int32_t number, CuChainSlot* out);
int load(const CuHost* self, CuDeviceId id, int32_t number, const CuChainLoad* want, CuChainLoaded* out);
int remove(const CuHost* self, CuDeviceId id, int32_t number, CuDeviceId device, uint32_t flags, CuChainLoaded* out);

// ---- service_chain_sends.cpp ----
int sendCount(CuDeviceId id);
int send(CuDeviceId id, int32_t number, CuChainSend* out);
int setSend(const CuHost* self, CuDeviceId id, int32_t number, const CuChainSendEdit* want, CuChainResult* out);
int output(CuDeviceId id, CuChainDest* out);
int setOutput(const CuHost* self, CuDeviceId id, const CuChainDest* want, uint32_t flags, CuChainResult* out);
int destinations(CuDeviceId id, int32_t number, CuChainDest* out, int cap);

// ---- service_chain_move.cpp ----
int moveSlot(const CuHost* self, CuDeviceId id, int32_t from, int32_t to, CuDeviceId device, uint32_t flags, CuChainMoved* out);
int orderSlots(const CuHost* self, CuDeviceId id, const CuDeviceId* devices, int32_t count, uint32_t flags, CuChainMoved* out);

// ---- service_chain_midi.cpp ----
int midiOut(CuTrack track, CuMidiOut* out);
int midiPorts(CuTrack track, CuMidiPort* out, int cap);
int setMidiOut(const CuHost* self, CuTrack track, const CuMidiPort* want, int32_t channel, uint32_t flags, CuMidiOut* out);

// ---- service_chain_strip.cpp ----
int strip(CuDeviceId id, int32_t* slots, int cap);
int stripModules(int32_t number, CuChainPlugin* out, int cap);
int bypass(CuDeviceId id, int32_t number, int32_t* on);
int setBypass(const CuHost* self, CuDeviceId id, int32_t number, CuDeviceId device, int32_t on, uint32_t flags, CuChainResult* out);

// One switch of what a slot holds, read and written by `read` and `write`; the arguments are those of setBypass.
struct Switch {
    const char* name;
    int32_t (*read)(const Channel& ch, int32_t number);   // 0, 1; -1: what the slot holds has no such switch
    void    (*write)(const Channel& ch, int32_t number, bool on);
};
int setSwitch(const Switch& sw, const CuHost* self, CuDeviceId id, int32_t number, CuDeviceId device, int32_t on, uint32_t flags, CuChainResult* out);

// ---- service_chain_sidechain.cpp ----
int sideChain(CuDeviceId id, int32_t number, CuChainDest* out, int cap, int32_t* on);
int sideChainSources(CuDeviceId id, int32_t number, CuChainSource* out, int cap);
int setSideChain(const CuHost* self, CuDeviceId id, int32_t number, CuDeviceId device, int32_t on, uint32_t flags, CuChainResult* out);

} // namespace cucu::service::chain_api
