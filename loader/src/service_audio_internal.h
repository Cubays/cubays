#pragma once
// What the files of the core service cubays.exp.audio share: the calls into Cubase (service_audio_host.cpp), used by the
// functions that read (service_audio.cpp) and the ones that edit (service_audio_edit.cpp). What an edit makes of an event as
// numbers: service_audio_logic.h. Ids, contexts, the time map, the edit object and the rules for a refusal are those of
// cubays.exp.arrange (service_arrange_internal.h). UI thread.
#include <cstdint>
#include <string>
#include <vector>
#include <cubays/service_audio.h>
#include "service_arrange_internal.h"
#include "service_audio_logic.h"

namespace cucu::service::audio {

using arrange::CubaseTimeMap;
using arrange::Project;
using arrange::Ref;
using arrange::TrackRef;
using arrange::Verdict;
using arrange::refuse;

// ------------------------------------------------------------------ Cubase (service_audio_host.cpp)
// Nothing here catches a fault: a read is wrapped by its caller, a write must not be (runtime.h). "Object": IProjectObject* of
// an audio event or an audio part, borrowed.

bool resolveHost(std::string& why);       // every function behind a slot is the one that was read; false: no service

int32_t kindOf(void* object);             // CU_AUDIO_EVENT, CU_AUDIO_PART, 0: neither
bool    followsEvents();                  // Cubase's switch "Automation follows Events"

// What the events of a track or a part are read and edited with; of an audio event: the volume curve in it.
class Context {
public:
    Context(void* project, void* holder);
    explicit operator bool() const { return bool(iface_); }
    void* iface() const { return iface_.p; }                 // as a method of an event takes it
    void* main() const;                                      // MEditContext*, as a command takes it
    void* list() const;                                      // MListNode*
    void* root() const;                                      // MRoot* of the project
    bool putOnTop(void* object) const { return arrange::putOnTop(object, iface_); }
private:
    Ref iface_;
};

// The audio events and parts on a track or in a part, in the order of their starts.
std::vector<void*> eventsOf(void* holder, const Context& c);

bool isLinear(const Context& c);                            // the time base of the track

double startSeconds(void* object, const Context& c);
double endSeconds(void* object, const Context& c);
double offsetSeconds(void* object, const Context& c);

// Of an event, not of a part:
logic::Event readEvent(void* object, const Context& c);
void*       crossfadedBefore(void* object);                  // null: none
void*       crossfadedAfter(void* object);
std::string ownName(void* object);                           // "": it has none and shows the clip's
bool        hasVolumeCurve(void* object);
void*       clipOf(void* object);                            // PAudioClip*
bool        inMusicalMode(void* clip);
struct Clip { int64_t frames = 0; double sampleRate = 0, bpm = 0; int32_t uses = 0; std::string name, file; };
Clip        readClip(void* clip);
void        resolveClips();                                  // for the two below; without them the rest of the service is there
logic::Definition definitionOf(void* clip);                  // zeros where Cubase has none

// A copy that is in no project yet, at its new place on the time line `c` belongs to; `shared`: of a part, with the same events.
// Null: Cubase refused.
Ref copyOf(void* object, const Context& c, double startSeconds, bool shared = false);

// One edit of the events of one list, all of it done at commit. Every step computes from the event as it is before the edit.
class EventEdit {
public:
    EventEdit(void* project, const Context& c) : project_(project), context_(c) {}
    explicit operator bool() const { return edit_ && context_; }
    bool insert(Ref& object) { return edit_.insert(context_.iface(), object); }
    bool remove(void* object) { return edit_.remove(context_.iface(), object); }
    bool setStart(void* object, double seconds) { return edit_.setStart(object, context_.iface(), seconds); }     // moves, the length stays
    bool setEnd(void* object, double seconds) { return edit_.setEnd(object, context_.iface(), seconds); }
    void trimStart(void* object, double seconds);            // the end and the sound stay
    bool setMuted(void* object, bool muted) { return edit_.setMuted(object, context_.iface(), muted); }
    bool setPartName(void* object, const std::u16string& name) { return edit_.setName(object, context_.iface(), name); }
    // Of an event, not of a part:
    bool setOffset(void* object, double seconds);
    bool setGain(void* object, double gain);
    bool setFadeIn(void* object, double seconds);
    bool setFadeOut(void* object, double seconds);
    bool setOwnName(void* object, const std::u16string& name);
    bool setCrossfade(void* first, void* second);            // second null: takes it away
    void setPitch(void* object, double factor);
    void setStretch(void* object, double factor);            // the factor alone: length, offset and snap point are the caller's
    void scaleSnapPoint(void* object, double by);
    void cut(void* object, double seconds);                  // two new events in its place
    void add(void* command);                                 // takes its reference
    void commit() { edit_.commit(project_); }
private:
    void* project_;
    const Context& context_;
    arrange::ProjectEdit edit_;
};

// ------------------------------------------------------------------ shared by reads and edits (service_audio.cpp)
struct Place { TrackRef track; void* part = nullptr; void* object = nullptr; };   // part: the audio part it is in, null: on the track
Verdict findEvent(CuAudioEventId id, Place& out);
Verdict findAudioTrack(CuTrack track, TrackRef& out);

// ------------------------------------------------------------------ service_audio_edit.cpp
int editCut(const CuHost* self, CuAudioEventId event, double ppq, CuAudioEventId* beforeOut, CuAudioEventId* afterOut);
int editMove(const CuHost* self, const CuAudioEventId* events, int count, double byPpq);
int editCopy(const CuHost* self, CuAudioEventId event, CuTrack track, double startPpq, CuAudioEventId* out);
int editToTrack(const CuHost* self, CuAudioEventId event, CuTrack track, double startPpq, CuAudioEventId* out);
int editDelete(const CuHost* self, const CuAudioEventId* events, int count);
int editChange(const CuHost* self, CuAudioEventId event, const CuAudioChange* change);
int editCrossfade(const CuHost* self, CuAudioEventId first, CuAudioEventId second, int on);
int editStretch(const CuHost* self, CuAudioEventId event, int how, double value);
int keepEvent(const CuHost* self, CuAudioEventId event, CuAudioKept* out);
int editGlue(const CuHost* self, const CuAudioEventId* events, int count, CuAudioEventId* out);
int editRepeat(const CuHost* self, CuAudioEventId event, int times, double everyPpq, int shared, CuAudioEventId* idsOut);
int editRestore(const CuHost* self, CuAudioKept kept, CuTrack track, CuAudioEventId* out);
Verdict findSoundEvent(CuAudioEventId id, Place& at);        // one an edit may touch, no part

// ------------------------------------------------------------------ service_audio_clip.cpp
int editClip(const CuHost* self, CuAudioEventId event, const CuAudioClipChange* change);

// ------------------------------------------------------------------ service_audio_curve.cpp
void resolveCurves();                                        // without them the rest of the service is there
int  readVolumeCurve(CuAudioEventId event, CuAudioVolumePoint* out, int cap);
int  readFadeShape(CuAudioEventId event, int which, int* kind, CuAudioShapePoint* out, int cap);
int  editVolumeCurve(const CuHost* self, CuAudioEventId event, const CuAudioVolumePoint* points, int count);
int  editFadeShape(const CuHost* self, CuAudioEventId event, int which, int kind, const CuAudioShapePoint* points, int count);
// An MInterpolator, for a fade of the event as for one that is computed into the sound. Its x: 0 to 1 of the length.
Verdict canShape();
Ref     newShape(int32_t kind, const CuAudioShapePoint* points, int count);
int32_t kindOfShape(void* shape);
std::vector<logic::ShapePoint> pointsOf(void* shape);

// ------------------------------------------------------------------ service_audio_offline.cpp, _offline_host.cpp
void resolveOffline();                                       // without them the rest of the service is there
int  readProcesses(CuAudioEventId event, CuAudioProcess* out, int cap);
int  readProcessShape(CuAudioEventId event, int index, int* kind, CuAudioShapePoint* out, int cap);
int  readAlgorithm(int index, char* nameUtf8, int cap);
int  runProcesses(const CuHost* self, const CuAudioEventId* events, int eventCount, const CuAudioProcess* processes, int processCount, const char* titleUtf8);
int  dropProcesses(const CuHost* self, const CuAudioProcessAt* which, int count, const char* titleUtf8);
int  processState(const CuHost* self, uint64_t* rowOut);

} // namespace cucu::service::audio
