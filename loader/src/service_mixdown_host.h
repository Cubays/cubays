#pragma once
// The calls of cubays.exp.mixdown into Cubase (service_mixdown_host.cpp): what an exporter of Cubase is given and what it tells. UI thread.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace cucu::service::mixdown {

bool resolveHost(std::string& why);

struct Channel {
    void*       device = nullptr;         // VSTChannel*
    std::string name;
    bool        exports = false;          // Cubase offers it in its export window: not a MIDI channel, an input or a VCA fader
};
bool findChannel(uint64_t id, Channel& out);     // of the active project

// The audio channels a file of this mixer channel would have. 0: none at all, and Cubase, asked for it, never comes back: the thread that
// writes its files waits for a block of no bytes, also when the user exports by hand.
int widthOf(void* channel, int32_t effects);

uint64_t clock();                         // milliseconds
bool playing();
void stopPlaying();                       // a moment later

struct Order {
    std::vector<void*> channels;          // VSTChannel*
    std::wstring folder;                  // is there and empty
    int32_t effects = 0;                  // CuMixdownEffects
    int32_t bits = 24;
    double  rate = 48000;
    double  start = 0, end = 0;           // seconds of the project
    bool    waits = false;                // with Cubase's sleep of a second before and after it: the caller has not seen to it that all is quiet
};
inline bool g_faulted = false;            // Cubase faulted in an export: what it left behind is not known, so no other one in this session
struct Made {
    bool done = false;
    bool cancelled = false;               // by cancelRun or in the progress window
    std::vector<std::wstring> files;      // whole paths, in the order of the channels
    std::string text;                     // what Cubase would have said in a window
};
struct Told {                             // called from inside `run`
    std::function<void(int32_t from, int32_t end)> pass;     // Cubase begins to go through the song, in seconds
    std::function<void(int32_t second)> at;
};

// Cubase's export from its beginning to its end, with its progress window. The UI thread is in here all the time; Cubase takes messages now
// and then, so timers and tasks of the core run inside. Playing is stopped. Not guarded: a fault goes on to the caller, with Cubase's
// message window back in its place.
Made run(const Order& order, const Told& told);
void cancelRun();                         // ends the export that is in `run`, about a second later

} // namespace cucu::service::mixdown
