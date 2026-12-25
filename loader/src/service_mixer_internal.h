#pragma once
// The Cubase side of core service "cubays.exp.mixer" (service_mixer_values.cpp), used by service_mixer.cpp and, for the solo
// buttons around a render, by service_song_render.cpp.
// UI thread. The read functions call into Cubase without a guard of their own: service_mixer.cpp runs them under one.
// The write functions are never guarded: a fault during an edit belongs to the core's rule (runtime.h, callMod).
#include <cstdint>
#include <string>
#include <vector>
#include <cubays/service_mixer.h>
#include "service_mixer_logic.h"

namespace cucu::service::mixer_internal {

// Resolves and checks every map entry used below; false with the reason. Once per session.
bool resolve(std::string& why);

// A live channel of the active project.
struct Channel {
    void*   dev = nullptr;          // PMixerChannel* (a VSTChannel or a PMidiChannel)
    CuTrack track = nullptr;        // its track in the Track List; nullptr: an output or input channel
    bool    midi = false;
};

// The device's channel when it is one of the active project's mixer; dev null otherwise.
Channel channelOfDevice(void* dev);
void*   channelDeviceOfTrack(CuTrack track);          // also a MIDI track's, which model::channelOfTrack leaves out
void    audioChannels(std::vector<void*>& out);        // every one of the active project's mixer, inputs and outputs too
void*   channelDeviceById(uint64_t id);
void    outputChannels(std::vector<void*>& out);
std::string nameOf(const Channel& ch);

// One value of a channel: a Binding::Value*, nullptr when the channel has none, or when it is the pan of otherPanner.
void*       valueOf(const Channel& ch, uint32_t which);
bool        otherPanner(const Channel& ch);                       // a pan that one number does not say: two handles, surround
double      read(const Channel& ch, uint32_t which);              // in CuMixValue's unit
double      readNormalized(const Channel& ch, uint32_t which);
std::string readText(const Channel& ch, uint32_t which);          // as Cubase shows it
bool        editing(const Channel& ch, uint32_t which);           // the user or a mod holds it
double      topDb(const Channel& ch);                             // the top of the fader; 0 without an audio volume

double normOfDb(const Channel& ch, double db);                    // Cubase's fader law
double dbOfNorm(const Channel& ch, double normalized);

CuMixSoloState soloState(const Channel& ch);

// The curve of `which`; false: the channel has no track to look at. No lane is made.
bool lane(const Channel& ch, uint32_t which, bool& exists, int32_t& points);
bool automationSwitch(const Channel& ch, const char* name);       // "readEnable", "writeEnable"

// Links. A change of `which` takes these channels along now, as Cubase itself picks them.
struct Links {
    bool inGroup = false;
    bool qLink = false;
    bool vca = false;
};
Links linksOf(const Channel& ch);
void  linkedChannels(const Channel& ch, uint32_t which, std::vector<void*>& out);
bool  leads(const Channel& ch, uint32_t which);     // takes channels along without a link: a VCA fader, the mute of a group
uint32_t leadsOf(const Channel& ch, uint32_t values);   // which of `values` do
bool  linkHeld();                           // a control with linked channels is being held, on any channel

// One edit, as the owner's own.
void write(const Channel& ch, uint32_t which, double value);
// Runs `fn(ctx)` with Cubase's channel linking suspended, as Cubase itself does around its own edits of one channel; the
// linking is what it was afterwards, also when a fault passes through.
void withoutLinks(void (*fn)(void*), void* ctx);

} // namespace cucu::service::mixer_internal
