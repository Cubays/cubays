// Offline selftest of the core service cubays.exp.commands: a run from its start to its end, the rows it made, the texts of the
// list (service_commands.cpp, service_commands_logic.h) on a Cubase that is not there. Exit code 0 = all passed.
#include <windows.h>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include "log.h"
#include "runtime.h"
#include "service_arrange_edit_internal.h"
#include "service_arrange_internal.h"
#include "service_commands_host.h"
#include "service_logic.h"
#include "undo.h"
#include <cubays/service_commands.h>

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// --- the core and Cubase around the service -----------------------------------------------------------------------------
namespace {
bool g_ui = true, g_typing = false;
int g_can = CU_ARR_OK;
uint64_t g_project = 1;
std::string g_caller = "one";
std::vector<std::function<void()>> g_tasks;
std::vector<cucu::undo::HistoryRow> g_history;               // the newest first
const void* row(uintptr_t at) { return reinterpret_cast<const void*>(at * 16); }
void push(uintptr_t at, const char* title) { cucu::undo::HistoryRow r; r.action = row(at); r.title = title; g_history.insert(g_history.begin(), r); }

struct Made { const char* category; const char* name; const char* shownCategory; const char* shown; bool macro; std::vector<int> steps; };
const Made kMade[] = {
    { "Edit", "Duplicate", "编辑", "复制", false, {} }, { "Edit", "Undo", "编辑", "撤销", false, {} },
    { "File", "Quit", "文件", "退出", false, {} }, { "Macro", "Twice", "宏", "Twice", true, { 0, 1, 0 } },
};
std::function<int(const std::string&)> g_execute = [](const std::string&) { return 1; };
int g_executed = 0;
bool g_faults = false;
std::vector<std::pair<uintptr_t, const char*>> g_windows = { { 1, "Project" } };       // from the top
} // namespace

namespace cucu {
bool liveHostId(const CuHost*, std::string& id) { id = g_caller; return !g_caller.empty(); }
bool onUiThread() { return g_ui; }
const std::string& currentOwner() { return g_caller; }
void postToUi(std::function<void()> fn, HMODULE) { g_tasks.push_back(std::move(fn)); }
void logWrite(Level, const char*, const char*, ...) {}
namespace cb { long faultFilterOuter() { return EXCEPTION_EXECUTE_HANDLER; } }
namespace sym {
bool trusted() { return false; }                             // dialogOpen: not known
uintptr_t get(const char*) { return 0; }
int32_t off(const char*, int32_t otherwise) { return otherwise; }
} // namespace sym
namespace undo { std::vector<HistoryRow> historyRows() { return g_history; } }
namespace service {
extern const Desc kCommandsService;
namespace arrange {
struct Filed { std::string mod; const void* action; std::string title; };
std::vector<Filed> g_filed;
uint64_t rowAdd(const std::string& mod, const void* action, const std::string& title) { g_filed.push_back({ mod, action, title }); return g_filed.size(); }
bool resolveHost(std::string&) { return true; }
int editCan(const CuHost*, uint64_t) { return g_can; }
Verdict checkTyping() { return g_typing ? refuse(CU_ARR_BUSY, -1, "typing") : Verdict{}; }
Verdict findProject(const std::string&, Project& out)
{
    if (!g_project) return refuse(CU_ARR_NO_PROJECT, -1, "none");
    out.id = g_project;
    return {};
}
} // namespace arrange

namespace commands {
namespace { uint64_t g_ms = 1000; }                  // goes on only where a test says so
namespace { Command commandOf(const Made& m) { return { const_cast<Made*>(&m), m.macro, m.category, m.name }; } }
bool resolveHost(std::string&) { return true; }
bool eachCommand(const std::function<bool(const Command&, const std::function<Shown()>&)>& each)
{
    for (const Made& m : kMade)
        if (!g_faults && !each(commandOf(m), [&] { return Shown{ m.shownCategory, m.shown }; })) break;
    return !g_faults;
}
bool stepsOf(const Command& macro, const std::function<bool(const Command&, const std::function<Shown()>&)>& each)
{
    for (int i : static_cast<const Made*>(macro.object)->steps)
        if (!each(commandOf(kMade[i]), [&] { return Shown{ {}, kMade[i].shown }; })) break;
    return true;
}
std::vector<std::pair<std::string, std::string>> keyBindings() { return { { "Edit\nDuplicate", "Ctrl+D" }, { "Edit\nUndo", "Ctrl+Z" }, { "Edit\nDuplicate", "F2" } }; }
int wouldTake(const Command& c) { return c.name == "Duplicate" ? 1 : c.name == "Quit" ? -1 : 0; }
std::vector<Window> openWindows()
{
    std::vector<Window> out;
    for (const auto& [id, title] : g_windows) out.push_back({ row(id), title });
    return out;
}
uint64_t clockMs() { return g_ms; }
std::string frontWindow() { return g_windows.empty() ? "" : g_windows.front().second; }
int execute(const Command& c) { ++g_executed; return g_execute(c.name); }
} // namespace commands
} // namespace service
} // namespace cucu

using namespace cucu::service;
using namespace cucu::service::commands;

namespace {

const CuHost* self() { static CuHost host{}; return &host; }
const CuCommandsApi* api()
{
    static std::string why;
    static const void* table = kCommandsService.init(why);
    return static_cast<const CuCommandsApi*>(table);
}
void turn() { std::vector<std::function<void()>> now; now.swap(g_tasks); for (auto& t : now) t(); }
CuCmdRun stateOf(uint64_t run) { CuCmdRun r{ sizeof r, -9, -9, -9 }; const int s = api()->runState(self(), run, &r); if (s) r.state = s; return r; }
CuCmdRun overOf(uint64_t run) { stateOf(run); g_ms += Quiet::kMs + 40; return stateOf(run); }

void testPure()
{
    CHECK(isUtf8("Duplicate") && isUtf8("") && isUtf8("\xE5\xAE\x8F") && isUtf8("\xC3\xA5") && isUtf8("\xF0\x9F\x8E\xB9"));
    CHECK(!isUtf8("\xB8\xB4\xD6\xC6") && !isUtf8("\xC3") && !isUtf8("\xE5\xAE") && !isUtf8("\xC0\x80") && !isUtf8("a\x80"));

    const RowName a{ row(1), "a" }, b{ row(2), "b" }, c{ row(3), "c" }, again{ row(1), "other" };
    CHECK(rowsOnTop({ a }, { a }).empty() && rowsOnTop({}, {}).empty());
    CHECK((rowsOnTop({ a }, { c, b, a }) == std::vector<RowName>{ c, b }) && (rowsOnTop({}, { b, a }) == std::vector<RowName>{ b, a }));
    CHECK((rowsOnTop({ b, a }, { c, a }) == std::vector<RowName>{ c }));           // b was undone, then something was done
    CHECK(rowsOnTop({ b, a }, { a }).empty());                                     // only undone
    CHECK((rowsOnTop({ a }, { again }) == std::vector<RowName>{ again }));         // the address of an old one

    const Window w1{ row(1), "Project" }, w2{ row(2), "Bounce" }, w3{ row(3), "Project" };
    CHECK(openedSince({ w1 }, { w1 }).empty() && openedSince({ w1, w2 }, { w1 }).empty() && openedSince({ w1 }, { w2, w3, w1 }) == "Bounce" && openedSince({ w1 }, { w3, w1 }) == "Project");

    Quiet q;
    q.begin(1000, row(1));
    CHECK(!q.over(1000 + Quiet::kMs - 1, false, row(1)) && q.over(1000 + Quiet::kMs, false, row(1)));
    CHECK(!q.over(2000, false, row(2)) && !q.over(2100, false, row(2)) && q.over(2000 + Quiet::kMs, false, row(2)));    // a row came later
    CHECK(!q.over(5000, true, row(2)) && !q.over(5100, false, row(2)) && q.over(5000 + Quiet::kMs, false, row(2)));     // a dialog was open
    q.begin(1000, row(1), row(1), 5000);                                            // its first row comes late
    CHECK(!q.over(4000, false, row(1)) && !q.over(5900, false, row(1)) && q.over(6000, false, row(1)));
    q.begin(1000, row(1), row(1), 5000);
    CHECK(!q.over(4000, false, row(2)) && q.over(4000 + Quiet::kMs, false, row(2)));
    q.begin(1000, row(2), row(1), 5000);                                            // it is there already
    CHECK(q.over(1000 + Quiet::kMs, false, row(2)));
}

void testList()
{
    struct Got { std::vector<std::string> lines; int most = 100; } got;
    const auto put = [](void* ctx, const CuCmdInfo* i) -> int {
        Got& g = *static_cast<Got*>(ctx);
        g.lines.push_back(std::string(i->category) + "/" + i->name + "|" + i->categoryShown + "/" + i->nameShown + "|" + i->keys + (i->macro ? "|macro" : ""));
        return (int)g.lines.size() == g.most;
    };
    CHECK(api()->list(put, &got) == 4 && got.lines.size() == 4);
    CHECK(got.lines[0] == "Edit/Duplicate|编辑/复制|Ctrl+D, F2" && got.lines[2] == "File/Quit|文件/退出|" && got.lines[3] == "Macro/Twice|宏/Twice||macro");
    got = { {}, 2 };
    CHECK(api()->list(put, &got) == 2 && got.lines.size() == 2);                   // it had enough
    got = {};
    CHECK(api()->macroSteps("Macro", "Twice", put, &got) == 3 && got.lines[0] == "Edit/Duplicate|编辑/复制|" && got.lines[1] == "Edit/Undo|编辑/撤销|");
    CHECK(api()->macroSteps("Edit", "Undo", put, &got) == CU_CMD_GONE && api()->macroSteps("Macro", "Thrice", put, &got) == CU_CMD_GONE);
    CHECK(api()->canRun("Edit", "Duplicate") == 1 && api()->canRun("Edit", "Undo") == 0);
    CHECK(api()->canRun("Edit", "duplicate") == CU_CMD_GONE && api()->canRun("File", "Quit") == CU_CMD_FAULT && api()->canRun(nullptr, "x") == CU_CMD_BAD_ARG);
    char front[128];
    CHECK(api()->frontWindow(front, sizeof front) == CU_CMD_OK && std::string(front) == "Project" && api()->frontWindow(front, 0) == CU_CMD_BAD_ARG);
    g_faults = true;
    CHECK(api()->list(put, &got) == CU_CMD_FAULT);
    g_faults = false;
    CHECK(api()->list(nullptr, nullptr) == CU_CMD_BAD_ARG);
}

void testRun()
{
    push(1, "his");
    uint64_t run = 0;
    g_execute = [](const std::string&) { push(2, "Duplicate"); push(3, "Name"); return 1; };
    CHECK(api()->run(self(), "Edit", "Duplicate", 0, &run) == CU_CMD_OK && run);
    CHECK(g_executed == 0 && stateOf(run).state == CU_CMD_RUN_WAITING);             // not in this call
    uint64_t second = 9;
    CHECK(api()->run(self(), "Edit", "Undo", 0, &second) == CU_CMD_BUSY && !second);
    turn();
    CuCmdRun r = stateOf(run);
    CHECK(g_executed == 1 && r.state == CU_CMD_RUN_INSIDE && r.answer == CU_CMD_ANSWER_NONE && !r.rows);        // something can still come
    r = overOf(run);
    CHECK(r.state == CU_CMD_RUN_OVER && r.answer == CU_CMD_ANSWER_TAKEN && r.rows == 2);
    uint64_t rows[3] = {};
    CHECK(api()->runRows(self(), run, rows, 3) == 2 && rows[0] > rows[1] && rows[1]);
    CHECK(api()->runRows(self(), run, nullptr, 0) == 2 && api()->runRows(self(), run + 1, rows, 3) == CU_CMD_GONE);
    const arrange::Filed& newest = arrange::g_filed.at(rows[0] - 1);
    CHECK(newest.action == row(3) && newest.title == "Name" && newest.mod == "one");

    // one that comes later, and one that leaves nothing
    g_execute = [](const std::string&) { return 1; };
    CHECK(api()->run(self(), "Edit", "Duplicate", 0, &run) == CU_CMD_OK);
    turn();
    push(4, "Rendered");
    CHECK(stateOf(run).state == CU_CMD_RUN_INSIDE && overOf(run).rows == 1);
    CHECK(api()->run(self(), "Edit", "Duplicate", 0, &run) == CU_CMD_OK);
    turn();
    CHECK(overOf(run).rows == 0);

    // one that computes first: as long as it was told, or until the row is there
    CHECK(api()->run(self(), "Edit", "Duplicate", 60000, &run) == CU_CMD_OK);
    turn();
    CHECK(overOf(run).state == CU_CMD_RUN_INSIDE && api()->run(self(), "Edit", "Undo", 0, &second) == CU_CMD_BUSY);
    push(5, "Pitch Shift");
    CHECK(overOf(run).rows == 1 && stateOf(run).state == CU_CMD_RUN_OVER);
    CHECK(api()->run(self(), "Edit", "Duplicate", (int)Quiet::kMs + 300, &run) == CU_CMD_OK);
    turn();
    CHECK(overOf(run).state == CU_CMD_RUN_INSIDE && overOf(run).state == CU_CMD_RUN_OVER && !stateOf(run).rows);

    // what Cubase answers
    for (const auto& [says, answer] : { std::pair{ -1, CU_CMD_ANSWER_REFUSED }, std::pair{ 0, CU_CMD_ANSWER_NOBODY } }) {
        g_execute = [says = says](const std::string&) { return says; };
        CHECK(api()->run(self(), "Edit", "Undo", 0, &run) == CU_CMD_OK);
        turn();
        r = overOf(run);
        CHECK(r.state == CU_CMD_RUN_OVER && r.answer == answer);
    }
}

void testDialogAndOtherMods()
{
    // Cubase still has it: the mod asks, another one may not run anything, and the first one goes
    uint64_t run = 0, other = 0;
    int asked = 0;
    g_execute = [&](const std::string&) {
        asked = stateOf(run).state;
        CHECK(!*stateOf(run).windowUtf8);
        g_windows.insert(g_windows.begin(), { 2, "Bounce" });
        CHECK(!std::strcmp(stateOf(run).windowUtf8, "Bounce"));
        g_caller = "two";
        CHECK(api()->run(self(), "Edit", "Undo", 0, &other) == CU_CMD_BUSY && api()->runState(self(), run, std::make_unique<CuCmdRun>(CuCmdRun{ sizeof(CuCmdRun) }).get()) == CU_CMD_GONE);
        kCommandsService.onModDisconnect("one", false);
        CHECK(api()->run(self(), "Edit", "Undo", 0, &other) == CU_CMD_BUSY);           // still inside, whoever asked for it
        g_caller = "one";
        return 1;
    };
    CHECK(api()->run(self(), "Edit", "Duplicate", 0, &run) == CU_CMD_OK);
    turn();
    CHECK(asked == CU_CMD_RUN_INSIDE && stateOf(run).state == CU_CMD_GONE);
    g_execute = [](const std::string&) { return 1; };

    // it went before its turn
    const int before = g_executed;
    CHECK(api()->run(self(), "Edit", "Duplicate", 0, &run) == CU_CMD_OK);
    kCommandsService.onModDisconnect("one", false);
    turn();
    CHECK(g_executed == before);
}

void testNotNow()
{
    uint64_t run = 0;
    const int before = g_executed;
    for (const auto& [can, says] : { std::pair<int, int>{ CU_ARR_BUSY, CU_CMD_BUSY }, { CU_ARR_RECORDING, CU_CMD_BUSY }, { CU_ARR_NO_PROJECT, CU_CMD_NO_PROJECT }, { CU_ARR_FAULT, CU_CMD_FAULT } }) {
        g_can = can;
        CHECK(api()->run(self(), "Edit", "Duplicate", 0, &run) == says && !run);
    }
    g_can = CU_ARR_OK;
    g_typing = true;
    CHECK(api()->run(self(), "Edit", "Duplicate", 0, &run) == CU_CMD_BUSY);
    g_typing = false;
    CHECK(api()->run(self(), "Edit", "Triplicate", 0, &run) == CU_CMD_GONE);
    CHECK(api()->run(self(), "Edit", "Duplicate", 0, nullptr) == CU_CMD_BAD_ARG && api()->run(self(), "Edit", "Duplicate", -1, &run) == CU_CMD_BAD_ARG);
    CHECK(api()->run(self(), "Edit", "Duplicate", CU_COMMANDS_MOST_FIRST_ROW_MS + 1, &run) == CU_CMD_BAD_ARG);
    g_ui = false;
    CHECK(api()->run(self(), "Edit", "Duplicate", 0, &run) == CU_CMD_BAD_ARG);
    g_ui = true;

    CHECK(api()->run(self(), "Edit", "Duplicate", 0, &run) == CU_CMD_OK);              // he opens a menu before its turn
    g_can = CU_ARR_BUSY;
    turn();
    g_can = CU_ARR_OK;
    CuCmdRun r = stateOf(run);
    CHECK(r.state == CU_CMD_RUN_OVER && r.answer == CU_CMD_ANSWER_BUSY && g_executed == before);

    g_execute = [](const std::string&) { push(5, "x"); g_project = 2; return 1; };    // another project: its rows are not ours
    CHECK(api()->run(self(), "Edit", "Duplicate", 0, &run) == CU_CMD_OK);
    turn();
    r = overOf(run);
    CHECK(r.state == CU_CMD_RUN_OVER && r.rows == 0);

    CuCmdRun small{ 8 };
    CHECK(api()->runState(self(), run, &small) == CU_CMD_BAD_ARG && api()->runState(self(), run, nullptr) == CU_CMD_BAD_ARG);
    CHECK(api()->run(self(), "Edit", "Duplicate", 0, &run) == CU_CMD_OK);
    kCommandsService.onBeforeStopMods();
    const int last = g_executed;
    turn();
    CHECK(g_executed == last && api()->run(self(), "Edit", "Duplicate", 0, &run) == CU_CMD_UNAVAILABLE && api()->canRun("Edit", "Undo") == CU_CMD_UNAVAILABLE);
}

} // namespace

int main()
{
    SetConsoleOutputCP(CP_UTF8);
    testPure();
    testList();
    testRun();
    testDialogAndOtherMods();
    testNotNow();
    std::printf("service_commands selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
