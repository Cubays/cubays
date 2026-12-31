#pragma once
// The Cubase side of core service "cubays.exp.chain" (service_chain_plugins.cpp, service_chain_routing.cpp, and the hosts of
// single functions, service_chain_*_host.cpp), used by the service only. UI thread. The read functions call into Cubase without
// a guard of their own: service_chain.cpp runs them under one. setFx, movePlugin and write* are never guarded: a fault during a
// write belongs to the core's rule (runtime.h, callMod). Channels are those of cubays.exp.mixer (service_mixer_internal.h).
#include <cstdint>
#include <string>
#include <vector>
#include <cubays/service_chain.h>
#include "service_chain_logic.h"
#include "service_chain_midi_logic.h"
#include "service_chain_strip_logic.h"
#include "service_mixer_internal.h"

namespace cucu::service::chain_internal {

using mixer_internal::Channel;
using chain::logic::ClassId;
using chain::logic::Dest;
using chain::logic::SendValues;

// Resolve and check every map entry used below; false with the reason. Once per session.
bool resolvePlugins(std::string& why);
bool resolveRouting(std::string& why);

// A function Cubase has in the slot of a class's vtable, compared with its symbol.
struct SlotNeed { const char* rtti; int32_t sub; int32_t slot; const char* fn; };
bool checkSlots(const std::vector<SlotNeed>& needs, std::string& why);

// ---- installed plug-ins ----
struct Plugin {
    int32_t      kind = 0;         // CU_CHAIN_EFFECT, _INSTRUMENT, _MODULATOR
    bool         off = false;
    int32_t      inUse = 0;
    int32_t      limit = 0;        // the most that can be loaded at a time
    ClassId      id{};
    std::wstring name, maker;
    std::string  category;
};
void installed(uint32_t kinds, std::vector<Plugin>& out);
bool installedPlugin(const ClassId& id, int32_t kinds, Plugin& out);

// ---- slots (APluginSlot*) ----
int32_t     insertCount(const Channel& ch);
int32_t     modulatorCount(const Channel& ch);
void*       slotOf(const Channel& ch, int32_t slot);          // null: the channel has none with this number; the EQ's too, not the Pre section's
void*       instrumentSlot(const Channel& ch);
bool        missing(void* slot);
bool        deactivated(const Channel& ch, void* slot);       // the slot, or its track is disabled; true also when that is unclear
std::string identityIn(void* slot);                           // of the plug-in in the slot, "" for none
uint32_t    lossesOf(const Channel& ch, void* slot);          // CU_CHAIN_SLOT_LOSES: what goes with the plug-in in the slot
bool        frozen(const Channel& ch);
bool        recording();

// Cubase's own loading: takes the plug-in in the slot out, then makes the one with this class id (null: none).
void setFx(void* slot, const ClassId* id, bool defaultPreset);
// A new instrument on a layer of an instrument stack gets the stack's notes; nothing for any other channel. setFx leaves this out.
void joinStack(const Channel& ch);

// ---- sends and outputs ----
int32_t sendCount(const Channel& ch);
void*   sendValue(const Channel& ch, int32_t number, uint32_t part);   // Binding::Value* of one CU_CHAIN_* value, null: no such send
bool    hasOutput(const Channel& ch);
double  sendTopDb(const Channel& ch, int32_t number);
void    readSend(const Channel& ch, int32_t number, SendValues& out, std::string* levelText = nullptr);
Dest    readOutput(const Channel& ch);
uint32_t sendBusy(const Channel& ch, int32_t number);         // the values the user holds
bool    outputBusy(const Channel& ch);
void    destinations(const Channel& ch, int32_t number, std::vector<Dest>& out);   // number -1: of the output
// A send, an output or a direct routing of any channel goes into the side-chain of the plug-in in the slot.
bool    sideChained(void* slot);
bool    sideChainOn(void* slot);                              // the plug-in's own side-chain switch
bool    rerouted(void* slot);                                 // the Pin Connector or the arrangements are not Cubase's default

void writeSend(const Channel& ch, int32_t number, uint32_t which, const SendValues& to);
void writeOutput(const Channel& ch, const Dest& to);

void menuTags(void* menu, std::vector<int32_t>& tags, int depth = 0);   // of every item of a menu (UMenu*) that can be chosen, in its order

// ---- order of the inserts (service_chain_move_host.cpp). Not there: the rest of the service still works ----
bool    resolveMove(std::string& why);
int32_t preFaderSlots(const Channel& ch);                     // so many of the insert slots come before the fader
void    movePlugin(const Channel& ch, void* from, void* to);  // both slots of this channel; a write
struct AutomationSwitches { bool read = false, write = false; };
AutomationSwitches automationOf(void* plugin);
void    setAutomation(void* plugin, AutomationSwitches to);   // no history

// ---- the channel strip (service_chain_strip_host.cpp). Not there: the rest of the service still works ----
bool    resolveStrip(std::string& why);
void*   stripSlotOf(const Channel& ch, int32_t place);        // APluginSlot* of a CU_CHAIN_STRIP_* place
void*   deviceOf(const Channel& ch, int32_t number);          // what any slot holds, also the Pre section
void    modules(int32_t place, std::vector<Plugin>& out);     // place 0: of every place
bool    installedModule(const ClassId& id, int32_t place, Plugin& out);   // place 0: of any
int32_t bypassed(const Channel& ch, int32_t number);          // 0, 1; -1: no such value
void    writeBypass(const Channel& ch, int32_t number, bool on);

// ---- side-chains (service_chain_routing.cpp). Not there: the rest of the service still works ----
struct Source { uint64_t channel = 0; int32_t number = 0, input = 0; bool on = false; };   // as CuChainSource
bool    resolveSideChain(std::string& why);
void    sideInputs(void* slot, std::vector<Dest>& out);
void    sideSources(void* slot, std::vector<Source>& out);
int32_t sideSwitch(void* slot);                               // 0, 1; -1: the plug-in has none
void    writeSideSwitch(void* slot, bool on);

// ---- where a MIDI or instrument track plays (service_chain_midi_host.cpp). Not there: the rest of the service still works ----
bool resolveMidiOut(std::string& why);
bool playsMidi(const Channel& ch);
bool playsItsInstrument(const Channel& ch);                   // it has no other output
bool readMidiOut(const Channel& ch, int32_t& channel, chain::logic::Port& port);   // Cubase's channel number
bool midiPorts(const Channel& ch, std::vector<chain::logic::Port>& out);           // makes the menu anew
bool writesToAllSelected();                                   // the owner holds the keys with which a value goes to every selected track
void writeMidiChannel(const Channel& ch, int32_t channel);
void writeMidiPort(const Channel& ch, uint32_t id);

// ---- MixConsole History of the active project ----
struct HistoryTop { uint64_t undo = 0, redo = 0; std::string undoTitle, redoTitle; };
bool historyTop(HistoryTop& out);
// Cubase is in the middle of a change it notes: it loads into a slot of any type, or a MixConsole Undo / Redo is not applied yet.
bool changing();
// The pending slot change is one Cubase makes no entry of: its Idle finds no change in it, as after a replacement the user
// cancelled. It stays until the next slot change.
bool emptySlotChange();

} // namespace cucu::service::chain_internal
