#pragma once
// What the files of the core service cubays.exp.global share: the calls into Cubase (service_global_host.cpp), used by the
// functions that read (service_global.cpp) and the ones that write (service_global_edit.cpp). What the lists are after a write:
// service_global_logic.h. The edit a write belongs to is one of cubays.exp.arrange, whose time map, edit object and rules for a
// refusal are used here too (service_arrange_internal.h). UI thread.
#include <cstdint>
#include <string>
#include <vector>
#include <cubays/service_global.h>
#include "service_arrange_internal.h"
#include "service_global_logic.h"

namespace cucu::service::global {

using arrange::CubaseTimeMap;
using arrange::Project;
using arrange::ProjectEdit;
using arrange::Ref;
using arrange::Verdict;
using arrange::refuse;

// ------------------------------------------------------------------ Cubase (service_global_host.cpp)
// Nothing here catches a fault: a read is wrapped by its caller, a write must not be (runtime.h). "Object": IProjectObject*
// of an event, borrowed, as in cubays.exp.arrange.

bool resolveHost(std::string& why);       // every function behind a slot is the one that was read; false: no service

enum class What { Tempo, Signature, Marker, Chord, Arranger };
// One of the global tracks, and the context an edit of its events needs.
struct List {
    void* object = nullptr;               // null: the project has none
    void* event = nullptr;                // its MTrackEvent
    Ref   context;
    explicit operator bool() const { return object && context; }
};
List listOf(void* project, What what);
List makeList(void* project, What what);  // Marker, Chord and Arranger: a new track, put into the project; none when Cubase refused
std::vector<void*> eventsOf(const List& list, What what);   // from the left, only the ones this service writes
// For Tempo and Signature these two need nothing but resolveHost of cubays.exp.arrange: cubays.exp.song reads with them also
// when resolveHost here found something missing. All below needs it.

logic::Tempo tempoOf(const std::vector<void*>& events);
logic::Signatures signaturesOf(const std::vector<void*>& events);
logic::Limits tempoLimits();
double fixedTempo(void* project);
void   setTrackOn(void* project, bool on);       // Cubase writes no history for it

int  markerNumber(void* object);
bool isCycleMarker(void* object);

struct ChordRead {
    logic::Chord chord;
    std::string  name;
};
ChordRead chordOf(CubaseTimeMap& map, const List& list, void* object);
struct ChordFlags { bool autoScales = false, autoVoicings = false; };
ChordFlags chordFlags(const List& list);
int32_t scaleCount(const List& list);
int  followOf(void* trackObject);                // CuGlbFollow; -1: this track cannot follow

// New objects, in no project yet; null when Cubase refused a step.
Ref newTempo(CubaseTimeMap& map, const List& list, const logic::TempoPoint& p);
Ref newSignature(CubaseTimeMap& map, const List& list, const logic::Signature& s);
Ref newChord(CubaseTimeMap& map, const List& list, const logic::Chord& c);
Ref newMarker(CubaseTimeMap& map, const List& list, bool cycle, double startPpq, double endPpq, const std::u16string& name);
Ref newSection(CubaseTimeMap& map, const List& list, double startPpq, double endPpq, const std::u16string& name);
// Steps of an open edit.
bool setTempo(const ProjectEdit& edit, const List& list, void* object, double bpm);
bool setSignature(const ProjectEdit& edit, const List& list, void* object, int num, int den);
bool setMarkerNumber(const ProjectEdit& edit, const List& list, void* object, int number);

struct Chain { std::string name; bool active = false; std::vector<std::pair<void*, logic::Entry>> entries; };   // the object of the section; Entry::section is not filled
std::vector<Chain> chainsOf(const List& list);
int  arrangerMode(const List& list);             // 1, 0; -1: Cubase has the switch not yet
bool setArrangerMode(const List& list, bool on);

// ------------------------------------------------------------------ service_global_edit.cpp
// The two that cubays.exp.song uses too, with a group of its own open around them. What fails can have written a part of it:
// the caller takes its group back. `written` stays as it is when there is nothing to do. The bar as Cubase shows it.
Verdict writeTempo(const Project& project, double fromPpq, double toPpq, const std::vector<logic::TempoPoint>& points, logic::After after, CuGlbWritten& written);
Verdict writeSignature(const Project& project, int32_t bar, int32_t bars, int num, int den, CuGlbWritten& written);

// The whole list as it is to be (cubays.exp.time, after a stretch of the song went in or out): what differs is written, the list read again.
Verdict writeAllTempo(const Project& project, const logic::Tempo& now);
Verdict writeAllSignatures(const Project& project, const logic::Signatures& now);

int editTempoReplace(const CuHost* self, double fromPpq, double toPpq, const CuGlbTempoPoint* points, int count, int after, CuGlbWritten* out);
int editSetTempoTrack(const CuHost* self, int on, const char* titleUtf8);
int editSignatureSet(const CuHost* self, int32_t bar, int32_t bars, int32_t numerator, int32_t denominator, CuGlbWritten* out);
int editSignatureRemove(const CuHost* self, int32_t bar);
int editMarkerAdd(const CuHost* self, const CuSongMarker* m, int32_t* numberOut);
int editMarkerChange(const CuHost* self, const CuSongMarker* which, const CuSongMarker* to);
int editMarkerDelete(const CuHost* self, const CuSongMarker* which);
int editChordsReplace(const CuHost* self, double fromPpq, double toPpq, const CuGlbChord* chords, int count, int after, CuGlbWritten* out);
int editSectionAdd(const CuHost* self, const CuGlbSection* section, int32_t* indexOut);
int editSectionChange(const CuHost* self, int32_t index, uint32_t fields, const CuGlbSection* to);
int editSectionDelete(const CuHost* self, int32_t index);
int editSetArrangerMode(const CuHost* self, int on);

} // namespace cucu::service::global
