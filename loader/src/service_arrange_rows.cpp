// cubays.exp.arrange: the rows of the Edit History that mods made, whichever service made them: their numbers, what became of
// them, and Undo down to one.
#include <cstring>
#include "cubase.h"
#include "mixer_jobs.h"
#include "model.h"
#include "projectkey.h"
#include "service_abi_logic.h"
#include "service_arrange_edit_internal.h"
#include "undo.h"

namespace cucu::service::arrange {

namespace {

Rows g_rows;

// The rows belong to the open project: Cubase keeps its history while it is open, also when another one is active in between.
// Where the project has no key, to this visit of it.
uint64_t rowsProject()
{
    const uint64_t key = projectkey::of(cb::activeRoot());
    return key ? key : model::projectSerial() | 1ull << 63;
}

const Rows::Row* find(const std::string& mod, uint64_t row)
{
    const Rows::Row* r = g_rows.find(mod, row);
    return r && r->project == rowsProject() ? r : nullptr;
}

} // namespace

uint64_t rowAdd(const std::string& mod, const void* action, const std::string& title) { return g_rows.add(mod, rowsProject(), action, title); }
void rowReused(const void* action) { g_rows.reused(action); }
void rowsForget(const std::string& mod) { g_rows.forget(mod); }

int editRowState(const CuHost* self, uint64_t row)
{
    std::string mod;
    if (!caller(self, mod)) return CU_ARR_BAD_ARG;
    int answer = CU_ARR_FAULT;
    const bool ok = guarded([&] {
        Project project;
        if (Verdict v = findProject(mod, project); !v.ok()) { answer = v.status; return; }
        const Rows::Row* r = find(mod, row);
        if (!r) { answer = CU_ARR_GONE; return; }
        std::string undoTitle, redoTitle;
        const void* nextUndo = undo::nextRow(false, &undoTitle);
        const void* nextRedo = undo::nextRow(true, &redoTitle);
        answer = Rows::state(*r, nextUndo, undoTitle, nextRedo, redoTitle);
    });
    return ok ? answer : CU_ARR_FAULT;
}

int editRowUndo(const CuHost* self, uint64_t row)
{
    std::string mod;
    if (!caller(self, mod)) return CU_ARR_BAD_ARG;
    Project project;
    if (const Verdict v = checkStart(mod, 0, project); !v.ok()) return v.status;
    if (const Verdict v = checkTyping(); !v.ok()) return v.status;      // the row may be the one that made a track
    if (const int state = editRowState(self, row); state != CU_ARR_ROW_NEWEST) return state < 0 ? state : CU_ARR_NOT_NEWEST;
    if (!mixer_jobs::runWaiting()) return CU_ARR_BUSY;
    return undo::undoNextRow(g_rows.find(mod, row)->action) ? CU_ARR_OK : CU_ARR_FAILED;
}

// The number of a row of `mod`; one it has pushed itself gets its number here.
static uint64_t numberOf(const std::string& mod, const undo::HistoryRow& row)
{
    if (const uint64_t id = g_rows.idOf(mod, rowsProject(), row.action, row.title)) return id;
    return row.pushedBy == mod ? rowAdd(mod, row.action, row.title) : 0;
}

int editRowList(const CuHost* self, CuArrRow* out, int cap)
{
    std::string mod;
    if (!caller(self, mod) || cap < 0 || (out && cap && out[0].structSize < sizeof(CuArrRow))) return CU_ARR_BAD_ARG;
    const size_t stride = out && cap ? out[0].structSize : 0;
    int answer = CU_ARR_FAULT;
    const bool ok = guarded([&] {
        Project project;
        if (Verdict v = findProject(mod, project); !v.ok()) { answer = v.status; return; }
        const std::vector<undo::HistoryRow> rows = undo::historyRows();
        for (size_t i = 0; stride && i < rows.size() && i < static_cast<size_t>(cap); ++i) {
            CuArrRow r{ sizeof(CuArrRow), rows[i].done ? 1 : 0, numberOf(mod, rows[i]), rows[i].secondOfDay, 0, {} };
            abi::copyUtf8Z(r.titleUtf8, sizeof r.titleUtf8, rows[i].title);
            memcpy(reinterpret_cast<char*>(out) + i * stride, &r, sizeof r);
        }
        answer = static_cast<int>(rows.size());
    });
    return ok ? answer : CU_ARR_FAULT;
}

// With `any` also through rows of others.
static int undoDownTo(const CuHost* self, uint64_t row, bool any, int& undone)
{
    std::string mod;
    if (!caller(self, mod)) return CU_ARR_BAD_ARG;
    Project project;
    if (const Verdict v = checkStart(mod, 0, project); !v.ok()) return v.status;
    if (const Verdict v = checkTyping(); !v.ok()) return v.status;
    int answer = CU_ARR_NOT_NEWEST;
    std::vector<const void*> go;
    const bool ok = guarded([&] {
        if (!find(mod, row)) { answer = CU_ARR_GONE; return; }
        for (const undo::HistoryRow& r : undo::historyRows()) {
            if (!r.done) continue;
            const uint64_t number = numberOf(mod, r);
            if (!any && !number) return;
            go.push_back(r.action);
            if (number != row) continue;
            answer = CU_ARR_OK;
            return;
        }
    });
    if (!ok || answer != CU_ARR_OK) return ok ? answer : CU_ARR_FAULT;
    bool busy = false;
    bool (*const free)() = [] { return !undo::groupOpenNow() && dialogOpen() == 0 && popupOpen() == 0; };
    undone = undo::undoRows(go, busy, any ? free : nullptr);
    if (undone == static_cast<int>(go.size())) return CU_ARR_OK;
    return busy ? CU_ARR_BUSY : CU_ARR_FAILED;
}

int editRowsUndo(const CuHost* self, uint64_t row)
{
    int undone = 0;
    return undoDownTo(self, row, false, undone);
}

int editRowsUndoAll(const CuHost* self, uint64_t row, int* undoneOut)
{
    int undone = 0;
    const int answer = undoDownTo(self, row, true, undone);
    if (undoneOut) *undoneOut = undone;
    return answer;
}

void rowMade(const std::string& mod, const char* title)
{
    std::string now;
    const void* row = undo::nextRow(false, &now);
    if (row && title && now == title) rowAdd(mod, row, now);
}

} // namespace cucu::service::arrange
