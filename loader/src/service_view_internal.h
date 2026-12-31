#pragma once
// What the files of the core service "cubays.exp.view" share: the calls into Cubase (service_view_select_host.cpp,
// service_view_show_host.cpp), selecting (service_view_select.cpp), where the owner types (service_view_typing.cpp) and showing (service_view.cpp). Tracks, parts, notes and
// times are those of cubays.exp.arrange (service_arrange_internal.h). UI thread.
#include <string>
#include <vector>
#include <cubays/service_view.h>
#include "service_arrange_internal.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::view {

// ---- selecting (service_view_select_host.cpp). "Object": IProjectObject of a track, part, note or other event. Runs unguarded. ----
bool resolveSelect(std::string& why);
bool isSelected(void* object);
void setSelected(void* object, bool on);                    // this one only
bool tracksFollowEvents();                                  // "Track Selection Follows Event Selection"
bool selectInWindow(const std::vector<void*>& objects);     // these events in the project window, nothing else; scrolls to the first
void tellSelection();                                       // what follows the selection hears of it now, not a turn later
void dropArming(const std::vector<void*>& tracks);          // the arming of these tracks that waits since their selection changed

// ---- the project window (service_view_show_host.cpp). Runs unguarded. ----
bool  resolveShow(std::string& why);
void* projectWindow();                                      // UWindow* of the active project, null: none
void* windowController();                                   // its MTimeEditController*, null: none
bool  windowHidden();                                       // minimised, or not there
bool  scrollToTrack(void* track);                           // false: the Track List does not show it (hidden, in a closed folder)
bool  visibleSeconds(double& start, double& end);
bool  zoomToSeconds(double start, double end);              // one step of Cubase's zoom history
bool  resolveScroll(std::string& why);                      // what scrollToSeconds needs besides resolveShow
bool  scrollToSeconds(double start);                        // there to the left edge, the zoom as it is
bool  editorShown();                                        // the Lower Zone is open with the editor
bool  openEditor();
bool  editorFollowsSelection();                             // "Editor Content Follows Event Selection"
void* controllerOf(void* window);                           // GEditController* of any window of Cubase, null: it has none of this kind

// ---- what would take the keyboard from the owner (service_view_typing.cpp) ----
bool resolveTyping(std::string& why);
bool typesInWindow();                                       // in a text field of Cubase that ends when other events are selected
bool typesInLowerZone();                                    // in what the editor would take the place of

// ---- service_view.cpp ----
// CU_VIEW_OK with the project, when something can be selected or shown now.
int ready(const CuHost* self, std::string& owner, arrange::Project& project);
int statusOf(const arrange::Verdict& v);                    // of what cubays.exp.arrange answers

// ---- service_view_select.cpp ----
int selectedTracks(CuTrack* out, int cap);
int selectedParts(CuArrPartId* out, int cap);
int selectedNotes(CuArrPartId part, CuArrNoteId* out, int cap);
int keepSelection(const CuHost* self, uint64_t* kept);
int putSelectionBack(const CuHost* self, uint64_t kept);
int selectTracks(const CuHost* self, const CuTrack* tracks, int count);
int selectTracksAsClicked(const CuHost* self, const CuTrack* tracks, int count);
int selectParts(const CuHost* self, const CuArrPartId* parts, int count);
int selectNotes(const CuHost* self, CuArrPartId part, const CuArrNoteId* notes, int count);
void forgetSelections(const std::string& mod);

// ---- service_view_pointing.cpp ----
int selectedRange(CuViewRange* out, CuTrack* tracks, int cap, int* count);
int editorRange(CuViewRange* out, CuArrPartId* parts, int cap, int* count);
int editorParts(CuView view, CuArrPartId* parts, int cap);

} // namespace cucu::service::view
