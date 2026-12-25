// Core service "cubays.exp.commands" v1 (sdk/include/cubays/service_commands.h): the function table and the one run there can be.
// Finding, asking and running in Cubase: service_commands_host.cpp. When a run is over and which rows are its own:
// service_commands_logic.h.
//
// A command that opens a dialog comes back only when the dialog is closed. So it runs from a task of the core: Cubase's windows,
// the core's timers and the mod go on meanwhile.
#include <windows.h>
#include <algorithm>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>
#include <cubays/service_commands.h>
#include "log.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_arrange_edit_internal.h"
#include "service_arrange_internal.h"
#include "service_checks.h"
#include "service_commands_host.h"
#include "service_logic.h"
#include "symbols.h"
#include "undo.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::commands {
namespace {

struct Run {
    uint64_t id = 0;
    std::string category, name;
    int state = CU_CMD_RUN_WAITING, answer = CU_CMD_ANSWER_NONE;
    int took = CU_CMD_ANSWER_NONE;                  // the answer, while it is not over yet
    uint64_t project = 0;
    uint64_t firstRowMs = 0;
    std::vector<RowName> before;
    std::vector<Window> windows;
    Quiet quiet;
    std::vector<uint64_t> rows;                     // the newest first
};
std::map<std::string, Run> g_runs;                  // the last one of each mod
uint64_t g_lastId = 0;
bool g_inside = false;                              // also when the mod that asked is gone by now
bool g_stopped = false;

std::vector<RowName> rowsNow()
{
    std::vector<RowName> out;
    arrange::guarded([&] {
        for (undo::HistoryRow& r : undo::historyRows())
            if (r.done) out.push_back({ r.action, std::move(r.title) });
    });
    return out;
}
const void* topOf(const std::vector<RowName>& rows) { return rows.empty() ? nullptr : rows.front().action; }

bool find(const char* category, const char* name, Command& out)
{
    if (!category || !name) return false;
    bool found = false;
    eachCommand([&](const Command& c, const std::function<Shown()>&) {
        if (c.name != name || c.category != category) return true;
        out = c;
        found = true;
        return false;
    });
    return found;
}

Run* runOf(const std::string& mod, uint64_t id)
{
    const auto at = g_runs.find(mod);
    return at != g_runs.end() && at->second.id == id ? &at->second : nullptr;
}

// Not over: whether it is now.
void look(const std::string& mod, Run& r)
{
    if (r.state != CU_CMD_RUN_INSIDE || g_inside) return;
    const std::vector<RowName> now = rowsNow();
    if (!r.quiet.over(GetTickCount64(), dialogOpen() == 1, topOf(now))) return;
    r.state = CU_CMD_RUN_OVER;
    r.answer = r.took;
    arrange::Project project;
    if (!arrange::findProject(mod, project).ok() || project.id != r.project) return;     // its rows are in another history
    const std::vector<RowName> made = rowsOnTop(r.before, now);
    for (size_t i = made.size(); i-- > 0;) r.rows.push_back(arrange::g_arr.rows.add(mod, project.id, made[i].action, made[i].title));
    std::reverse(r.rows.begin(), r.rows.end());
    CU_LOGI("cubays.exp.commands: [%s] %s/%s is over, answer %d, %d row(s)", mod.c_str(), r.category.c_str(), r.name.c_str(), r.answer, (int)r.rows.size());
}

int busy(const CuHost* self)
{
    if (g_inside) return CU_CMD_BUSY;
    switch (const int can = arrange::editCan(self, 0)) {
    case CU_ARR_OK: return arrange::checkTyping().ok() ? CU_CMD_OK : CU_CMD_BUSY;
    case CU_ARR_NO_PROJECT: return CU_CMD_NO_PROJECT;
    case CU_ARR_BAD_ARG: return CU_CMD_BAD_ARG;
    case CU_ARR_FAULT: return CU_CMD_FAULT;
    default: return can > 0 ? CU_CMD_OK : CU_CMD_BUSY;
    }
}

void begin(const CuHost* self, const std::string& mod, uint64_t id)
{
    Run* r = runOf(mod, id);
    if (!r || r->state != CU_CMD_RUN_WAITING || g_stopped) return;                       // the mod went, or it is another load of it
    const auto over = [&](int answer) { r->state = CU_CMD_RUN_OVER; r->answer = answer; };
    std::string still;
    if (!liveHostId(self, still) || still != mod) return over(CU_CMD_ANSWER_REFUSED);
    if (busy(self) != CU_CMD_OK) return over(CU_CMD_ANSWER_BUSY);
    Command c;
    arrange::Project project;
    if (!find(r->category.c_str(), r->name.c_str(), c) || !arrange::findProject(mod, project).ok()) return over(CU_CMD_ANSWER_REFUSED);
    r->project = project.id;
    r->before = rowsNow();
    r->windows = openWindows();
    r->state = CU_CMD_RUN_INSIDE;
    CU_LOGI("cubays.exp.commands: [%s] runs %s/%s", mod.c_str(), r->category.c_str(), r->name.c_str());
    int took = 0;
    {
        struct Inside { Inside() { g_inside = true; } ~Inside() { g_inside = false; } } inside;   // also when a fault goes through here
        took = execute(c);
    }
    r = runOf(mod, id);                                                                   // the mod can have gone meanwhile
    if (!r) return;
    r->took = took == -1 ? CU_CMD_ANSWER_REFUSED : took ? CU_CMD_ANSWER_TAKEN : CU_CMD_ANSWER_NOBODY;
    r->quiet.begin(GetTickCount64(), topOf(rowsNow()), topOf(r->before), r->took == CU_CMD_ANSWER_TAKEN ? r->firstRowMs : 0);
}

int svcRun(const CuHost* self, const char* category, const char* name, int firstRowMs, uint64_t* runOut)
{
    std::string mod;
    if (!onUiThread() || !category || !name || !runOut || firstRowMs < 0 || firstRowMs > CU_COMMANDS_MOST_FIRST_ROW_MS || !liveHostId(self, mod)) return CU_CMD_BAD_ARG;
    *runOut = 0;
    if (g_stopped) return CU_CMD_UNAVAILABLE;
    for (auto& [owner, r] : g_runs) {
        look(owner, r);
        if (r.state != CU_CMD_RUN_OVER) return CU_CMD_BUSY;
    }
    if (const int s = busy(self)) return s;
    Command c;
    if (!find(category, name, c)) return CU_CMD_GONE;
    Run r;
    r.id = *runOut = ++g_lastId;
    r.category = c.category;
    r.name = c.name;
    r.firstRowMs = (uint64_t)firstRowMs;
    g_runs[mod] = std::move(r);
    postToUi([self, mod, id = g_lastId] { begin(self, mod, id); });
    return CU_CMD_OK;
}

int svcRunState(const CuHost* self, uint64_t run, CuCmdRun* out)
{
    std::string mod;
    if (!onUiThread() || !abi::sizeOk(out, sizeof(CuCmdRun)) || !liveHostId(self, mod)) return CU_CMD_BAD_ARG;
    Run* r = runOf(mod, run);
    if (!r) return CU_CMD_GONE;
    look(mod, *r);
    CuCmdRun now{ 0, r->state, r->answer, (int32_t)r->rows.size() };
    if (r->state != CU_CMD_RUN_WAITING) abi::copyUtf8Z(now.windowUtf8, sizeof now.windowUtf8, openedSince(r->windows, openWindows()));
    abi::copyOut(out, now);
    return CU_CMD_OK;
}

int svcRunRows(const CuHost* self, uint64_t run, uint64_t* out, int cap)
{
    std::string mod;
    if (!onUiThread() || cap < 0 || !liveHostId(self, mod)) return CU_CMD_BAD_ARG;
    const Run* r = runOf(mod, run);
    if (!r) return CU_CMD_GONE;
    for (size_t i = 0; out && i < r->rows.size() && i < (size_t)cap; ++i) out[i] = r->rows[i];
    return (int)r->rows.size();
}

int tell(CuCmdFn fn, void* ctx, const Command& c, const Shown& shown, const std::string& category, const std::string& keys)
{
    const CuCmdInfo info{ sizeof info, c.macro, c.category.c_str(), c.name.c_str(), category.c_str(), shown.name.c_str(), keys.c_str() };
    return fn(ctx, &info);
}

// The mod is called after the walk: no fault of its own ends in the guard around Cubase's list.
struct Told { Command command; Shown shown; };

int svcList(CuCmdFn fn, void* ctx)
{
    if (!onUiThread() || !fn) return CU_CMD_BAD_ARG;
    if (g_stopped) return CU_CMD_UNAVAILABLE;
    std::unordered_map<std::string, std::string> keys;
    for (const auto& [command, key] : keyBindings()) {
        std::string& all = keys[command];
        all += (all.empty() ? "" : ", ") + key;
    }
    std::vector<Told> found;
    if (!eachCommand([&](const Command& c, const std::function<Shown()>& shown) { return found.push_back({ c, shown() }), true; })) return CU_CMD_FAULT;
    int n = 0;
    for (const Told& t : found) {
        const auto key = keys.find(t.command.category + '\n' + t.command.name);
        ++n;
        if (tell(fn, ctx, t.command, t.shown, t.shown.category, key == keys.end() ? std::string() : key->second)) break;
    }
    return n;
}

int svcMacroSteps(const char* category, const char* name, CuCmdFn fn, void* ctx)
{
    if (!onUiThread() || !fn || !category || !name) return CU_CMD_BAD_ARG;
    if (g_stopped) return CU_CMD_UNAVAILABLE;
    Command c;
    if (!find(category, name, c) || !c.macro) return CU_CMD_GONE;
    std::vector<Told> found;
    if (!stepsOf(c, [&](const Command& step, const std::function<Shown()>& shown) { return found.push_back({ step, shown() }), true; })) return CU_CMD_FAULT;
    std::map<std::string, std::string> shownCategory;
    for (const Told& t : found) shownCategory[t.command.category];
    eachCommand([&](const Command& at, const std::function<Shown()>& shown) {
        const auto wanted = shownCategory.find(at.category);
        if (wanted != shownCategory.end() && wanted->second.empty()) wanted->second = shown().category;
        return true;
    });
    int n = 0;
    for (const Told& t : found) {
        ++n;
        if (tell(fn, ctx, t.command, t.shown, shownCategory[t.command.category], {})) break;
    }
    return n;
}

int svcCanRun(const char* category, const char* name)
{
    if (!onUiThread() || !category || !name) return CU_CMD_BAD_ARG;
    if (g_stopped) return CU_CMD_UNAVAILABLE;
    Command c;
    if (!find(category, name, c)) return CU_CMD_GONE;
    const int answer = wouldTake(c);
    return answer < 0 ? CU_CMD_FAULT : answer;
}

int svcFrontWindow(char* titleUtf8, int cap)
{
    if (!onUiThread() || !titleUtf8 || cap <= 0) return CU_CMD_BAD_ARG;
    if (g_stopped) return CU_CMD_UNAVAILABLE;
    abi::copyUtf8Z(titleUtf8, (size_t)cap, frontWindow());
    return CU_CMD_OK;
}

const CuCommandsApi kTable = {
    CU_COMMANDS_API_VERSION, (uint32_t)sizeof(CuCommandsApi), 0, 0, svcList, svcMacroSteps, svcCanRun, svcRun, svcRunState, svcRunRows, svcFrontWindow,
};

const void* init(std::string& why) { return arrange::resolveHost(why) && resolveHost(why) ? &kTable : nullptr; }
void modGone(const std::string& mod, bool) { g_runs.erase(mod); }
void stop() { g_stopped = true; }

} // namespace
} // namespace cucu::service::commands

namespace cucu::service {

extern const Desc kCommandsService = {
    CU_SVC_COMMANDS_NAME, CU_COMMANDS_API_VERSION, true, commands::init, commands::modGone, commands::stop, nullptr, nullptr,
};

} // namespace cucu::service
