#pragma once
// What the editing files of cubays.exp.arrange share: service_arrange_edit.cpp has the functions,
// service_arrange_tracks.cpp, service_arrange_controllers.cpp, service_arrange_kept.cpp and service_arrange_rows.cpp use them too. UI thread.
#include "service_arrange_internal.h"

namespace cucu::service::arrange {

using EditState = Edits::Edit::State;

inline bool countOk(const void* items, int count) { return count >= 0 && count <= CU_ARR_NOTES_MAX && (items || !count); }
bool caller(const CuHost* self, std::string& mod);          // which mod calls, on the UI thread
Verdict cubaseRefused(const char* what, int item = -1);
bool textOk(const char* utf8, std::u16string& out);         // a name or a title: not empty, UTF-8, not too long
Verdict checkLocks(const TrackRef& t, void* part);          // part null: only the track
Verdict checkStart(const std::string& mod, uint64_t projectId, Project& project);   // why nothing can begin now; project 0: the active one
Verdict checkTyping();                                      // no text field of Cubase is open

// The edit of `mod` still runs: its group is open, in the active project or in the one that was active at begin. (One that
// was left open is committed when the mod call returns: it is no edit any more.)
bool isOpen(const std::string& mod);
void rollBack(const CuHost* self, const std::string& mod, const Verdict& why);   // takes the open edit back, keeps `why` for lastError
Verdict findOpenPart(CuArrPartId id, PartRef& part);        // neither it nor its track is locked
bool isChild(void* parent, void* object);
// The notes of `part` these ids name: all there, unlocked and named once.
Verdict findNotes(void* part, const std::vector<uint64_t>& ids, std::vector<void*>& out);
bool sameSpan(const Span& a, const Span& b);                // within kEps
uint64_t idOfNew(Edits::Edit& e, void* object);             // of something this edit made: it ends when the edit is taken back

// One editing call, or the commit (it is no editing call: CuArrError.call says 0). `body(project, edit)` checks, then writes.
enum class Call { Edit, Commit };
template <class F> int editing(const CuHost* self, F&& body, Call call = Call::Edit)
{
    std::string mod;
    if (!caller(self, mod)) return CU_ARR_BAD_ARG;
    Project project;
    Verdict v = findProject(mod, project);
    if (const Edits::Edit* e = g_arr.edits.find(mod); e && e->state == EditState::Open) {
        if (!isOpen(mod)) g_arr.edits.end(mod);
        else if (v.ok() && e->project != project.id) v = refuse(CU_ARR_PROJECT_CHANGED, -1, "another project became active during the edit");
    }
    if (const int answer = g_arr.edits.admit(mod)) return answer;
    if (call == Call::Commit) g_arr.edits.find(mod)->calls = 0;
    if (v.ok()) v = body(project, *g_arr.edits.find(mod));
    if (!v.ok()) rollBack(self, mod, v);
    return v.status;
}

} // namespace cucu::service::arrange
