#pragma once
// cubays.exp.audio, Direct Offline Processing: Cubase's process list of a clip and the jobs that change it (service_audio_offline_host.cpp),
// for the functions of the service (service_audio_offline.cpp). Clips and events are PAudioClip* and MAudioEvent*, borrowed. UI thread.
#include <string>
#include <vector>
#include "service_audio_internal.h"

namespace cucu::service::audio::offline {

bool resolve(std::string& why);

bool busy();                      // Cubase computes, or a job waits
bool lastFailed();                // of the job that ended last

std::vector<CuAudioProcess> listOf(void* clip, double sampleRate);   // without the points
Ref shapeAt(void* clip, int index);                       // MInterpolator* of a fade or an envelope there; null: it is none
std::vector<std::string> algorithms();

Ref newProcess(const CuAudioProcess& p);                  // PAudioProcess*, null: Cubase made none, or it has no such algorithm
// Whether Cubase can use it on the sound of that event, and Cubase's own words why not.
bool canRun(void* process, void* event, void* clip, std::string& why);
bool hasSound(void* event);                               // some of its clip is heard
int  channelsOf(void* clip);

// What becomes one row: add and drop for as many events as there are, then start.
class Job {
public:
    Job();
    ~Job();
    Job(const Job&) = delete;
    Job& operator=(const Job&) = delete;
    bool ownClip(void* event, void* clip, const Context& c);   // for an event whose clip others show too: done at once
    bool add(void* event, void* clip, const std::vector<Ref>& processes);
    bool drop(void* event, void* clip, std::vector<uint32_t> indexes);
    bool start(void* root, const std::u16string& title);  // MRoot*. Not called: ownClip is taken back
    const void* command() const { return row_.p; }        // the row of the Edit History is made of it
private:
    bool take(void* event, void* clip, std::vector<uint32_t> indexes, const std::vector<Ref>* processes);
    Ref row_;                                             // MMacroCommand*
    std::vector<Ref> clips_, commands_;
    bool started_ = false;
};

} // namespace cucu::service::audio::offline
