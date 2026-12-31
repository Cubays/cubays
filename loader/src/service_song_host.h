#pragma once
// The calls into Cubase of the core service cubays.exp.song (service_song_host.cpp): transport, the fixed tempo, requests to
// Cubase's project plug-in; service_song_clip.cpp: audio files. Tempo and time signature events: service_global_internal.h.
// UI thread. Nothing here catches a fault (service_arrange_internal.h).
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "service_arrange_internal.h"

struct HWND__;

namespace cucu::service::song {

using arrange::Ref;

bool resolveHost(std::string& why);      // also that of cubays.exp.arrange, whose calls are used here

// Cubase's transport as it offers it to its project plug-in; every position in seconds.
class Transport {
public:
    Transport();
    explicit operator bool() const { return bool(it_); }
    bool   playing() const;
    bool   cycle() const;
    double position() const;             // the project cursor, while playing too
    double left() const;
    double right() const;
    void   play() const;                 // Cubase begins a moment later, and stops a moment later too
    void   stop() const;
    void   locate(double seconds) const;
    void   setLocators(double left, double right) const;
    void   setCycle(bool on) const;
private:
    Ref it_;
};

// The tempo that plays while the Tempo track is off (arrange::tempoFixed); read: global::fixedTempo.
bool setFixedTempo(void* project, double bpm);   // one step of the Edit History

int  requestStatus();                    // CU_SONG_OK, or why Cubase would not come to a request (service_song_logic.h, Queue)
// Hands a request to Cubase's project plug-in, which works it off in a later turn of Cubase's own queue, on the UI thread. A
// render runs its whole progress window inside that turn. `done(ok, answer)` runs once, as a task of the core after it (never
// inside this call); ok false: Cubase did not come to an answer. False: not sent, `done` never runs.
bool request(const std::string& json, std::function<void(bool ok, const std::string& answer)> done);

// ------------------------------------------------------------------ service_song_clip.cpp
bool   resolveClips(std::string& why);
Ref    pathObject(const std::u16string& path);   // FNPath*, as Cubase takes the name of a file
double projectRate(void* project);       // sample rate
// The clip of a WAV or AIFF file in the project's Pool, which owns it; null: Cubase does not take the file. `copy`: a copy in the
// project's Audio folder and sample rate, else the file where it is. Not in the Edit History.
void*  importClip(void* project, const std::u16string& path, bool copy);
// Whether it can follow: it has a tempo and is not sliced at its hitpoints. Else clipThatFollows opens a message box of Cubase's.
bool   canFollow(void* clip);
// The same clip so that it follows the tempo or keeps its own length: itself while no event uses it, else another version of it in the
// Pool, as those events stay as they are. Null: Cubase refused. Not in the Edit History.
void*  clipThatFollows(void* project, void* clip, bool follows);
double clipRate(void* clip);
double clipSeconds(void* clip);
// The whole clip as an event at that time, in no project yet. `trackContext`: of the track it is for.
Ref    newAudioEvent(const Ref& trackContext, void* clip, double seconds);

// ------------------------------------------------------------------ service_song_quiet.cpp
// `then` runs a moment later, when a request may go out: Cubase's windows take no clicks and shortcuts from shortly before it until its
// progress window is there, for two seconds at the longest. `quiet` false: the user kept a button or key down or a menu open.
void whenQuiet(std::function<void(bool quiet)> then);
void resumeInput();                      // the pause is not needed any more
bool keysReachCubase(HWND__* focus);     // a key pressed there can be a shortcut of Cubase's: no text field, no window of a mod or plug-in
bool inHand();                           // the user holds a mouse button or a key down, or has a menu or list open

} // namespace cucu::service::song
