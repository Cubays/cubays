// Offline selftest of the Edit History rows of mods (service_arrange_rows.cpp): a row a command of Cubase's made (runRows), one of an
// offline process (processState) and one of another service (rowMade), asked for in their project, in another one and after it, on a
// Cubase that is not there. Exit code 0 = all passed.
#include <windows.h>
#include <cstdio>
#include <functional>
#include "log.h"
#include "mixer_jobs.h"
#include "model.h"
#include "projectkey.h"
#include "runtime.h"
#include "service_arrange_edit_internal.h"
#include "service_audio_offline.h"
#include "service_commands_host.h"
#include "service_logic.h"
#include "undo.h"
#include <cubays/service_commands.h>

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// --- the core and Cubase around it --------------------------------------------------------------------------------------
namespace {
using cucu::undo::HistoryRow;

struct Song { uint64_t key; std::vector<HistoryRow> history; };     // the newest first
uint64_t g_key = 0;                                                 // the last one given: never one twice
Song g_songs[2] = { { ++g_key, {} }, { ++g_key, {} } };
Song* g_song = &g_songs[0];
uint64_t g_visit = 1;
bool g_keys = true;                                                 // projectkey can tell
void open(int i) { g_song = &g_songs[i]; ++g_visit; }

uintptr_t g_action = 0;
const void* push(const char* title)
{
    std::erase_if(g_song->history, [](const HistoryRow& r) { return !r.done; });
    HistoryRow r;
    r.action = reinterpret_cast<const void*>(++g_action * 16);
    r.title = title;
    g_song->history.insert(g_song->history.begin(), r);
    return r.action;
}
HistoryRow* next(bool redo)
{
    HistoryRow* last = nullptr;
    for (HistoryRow& r : g_song->history) {
        if (r.done) return redo ? last : &r;
        last = &r;
    }
    return redo ? last : nullptr;
}
std::vector<std::function<void()>> g_tasks;
uint64_t g_ms = 1000;                                               // goes on only where a test says so
size_t g_processes = 0;                                             // that the event has
int g_command = 0;                                                  // what the process' row is known by
const void* g_processRow = nullptr;
} // namespace

namespace cucu {
bool liveHostId(const CuHost*, std::string& id) { id = "one"; return true; }
bool onUiThread() { return true; }
const std::string& currentOwner() { static const std::string one = "one"; return one; }
void postToUi(std::function<void()> fn, HMODULE) { g_tasks.push_back(std::move(fn)); }
void logWrite(Level, const char*, const char*, ...) {}
namespace cb {
long faultFilterOuter() { return EXCEPTION_EXECUTE_HANDLER; }
void* activeRoot() { return g_song; }
bool isTypeOfCached(void*, const char*) { return false; }
} // namespace cb
namespace sym {
bool trusted() { return false; }                                    // dialogOpen: not known
uintptr_t get(const char*) { return 0; }
int32_t off(const char*, int32_t otherwise) { return otherwise; }
} // namespace sym
namespace model { uint64_t projectSerial() { return g_visit; } }
namespace projectkey { uint64_t of(void* root) { return g_keys ? static_cast<Song*>(root)->key : 0; } }
namespace mixer_jobs { bool runWaiting() { return true; } }
namespace undo {
bool groupOpenNow() { return false; }
std::vector<HistoryRow> historyRows() { return g_song->history; }
const void* nextRow(bool redo, std::string* title)
{
    const HistoryRow* r = next(redo);
    if (title) *title = r ? r->title : "";
    return r ? r->action : nullptr;
}
bool undoNextRow(const void* row) { HistoryRow* r = next(false); return r && r->action == row && !(r->done = false); }
int undoRows(const std::vector<const void*>& rows, bool&, bool (*)())
{
    int n = 0;
    for (const void* row : rows) n += undoNextRow(row);
    return n;
}
HistoryRow rowOf(const void* command)
{
    for (const HistoryRow& r : g_song->history)
        if (command == &g_command && r.action == g_processRow) return r;
    return {};
}
} // namespace undo

namespace service {
extern const Desc kCommandsService;
namespace arrange {
State g_arr;
int readingFault(const char*) { return CU_ARR_FAULT; }
Ref::~Ref() {}
bool resolveHost(std::string&) { return true; }
bool caller(const CuHost*, std::string& mod) { mod = "one"; return true; }
int editCan(const CuHost*, uint64_t) { return CU_ARR_OK; }
bool isOpen(const std::string&) { return false; }
bool textOk(const char*, std::u16string& out) { out = u"x"; return true; }
void* eventOfObject(void* object) { return object; }
Verdict cubaseRefused(const char* what, int item) { return refuse(CU_ARR_FAILED, item, "%s", what); }
Verdict checkTyping() { return {}; }
Verdict findProject(const std::string&, Project& out) { out.id = g_visit; return {}; }
Verdict checkStart(const std::string& mod, uint64_t, Project& project) { return findProject(mod, project); }
} // namespace arrange

namespace audio {
Context::Context(void*, void*) : iface_(&g_command) {}
void* Context::root() const { return g_song; }
int32_t kindOf(void*) { return CU_AUDIO_EVENT; }
void* clipOf(void* object) { return object; }
Clip readClip(void*) { return {}; }
Verdict canShape() { return {}; }
int32_t kindOfShape(void*) { return 0; }
std::vector<logic::ShapePoint> pointsOf(void*) { return {}; }
Verdict findEvent(CuAudioEventId, Place& out) { out.object = out.track.object = &g_command; return {}; }
Verdict findSoundEvent(CuAudioEventId id, Place& at) { return findEvent(id, at); }
namespace offline {
bool resolve(std::string&) { return true; }
bool busy() { return false; }
bool lastFailed() { return false; }
std::vector<CuAudioProcess> listOf(void*, double) { return std::vector<CuAudioProcess>(g_processes); }
Ref shapeAt(void*, int) { return {}; }
std::vector<std::string> algorithms() { return {}; }
Ref newProcess(const CuAudioProcess&) { return {}; }
bool canRun(void*, void*, void*, std::string&) { return true; }
bool hasSound(void*) { return true; }
int channelsOf(void*) { return 2; }
Job::Job() = default;
Job::~Job() = default;
bool Job::ownClip(void*, void*, const Context&) { row_.p = &g_command; return true; }
bool Job::add(void*, void*, const std::vector<Ref>&) { return true; }
bool Job::drop(void*, void*, std::vector<uint32_t>) { return true; }
bool Job::start(void*, const std::u16string&) { --g_processes; g_processRow = push("Reverse"); return true; }
} // namespace offline
} // namespace audio

namespace commands {
bool resolveHost(std::string&) { return true; }
bool eachCommand(const std::function<bool(const Command&, const std::function<Shown()>&)>& each)
{
    each({ &g_command, false, "Edit", "Duplicate" }, [] { return Shown{}; });
    return true;
}
bool stepsOf(const Command&, const std::function<bool(const Command&, const std::function<Shown()>&)>&) { return true; }
std::vector<std::pair<std::string, std::string>> keyBindings() { return {}; }
int wouldTake(const Command&) { return 1; }
std::vector<Window> openWindows() { return {}; }
uint64_t clockMs() { return g_ms; }
std::string frontWindow() { return {}; }
int execute(const Command&) { push("Duplicate"); return 1; }
} // namespace commands
} // namespace service
} // namespace cucu

using namespace cucu::service;

namespace {

const CuHost* self() { static CuHost host{}; return &host; }

uint64_t byCommand()
{
    static std::string why;
    static const auto* api = static_cast<const CuCommandsApi*>(kCommandsService.init(why));
    uint64_t run = 0, row = 0;
    CHECK(api->run(self(), "Edit", "Duplicate", 0, &run) == CU_CMD_OK);
    std::vector<std::function<void()>> now;
    now.swap(g_tasks);
    for (auto& t : now) t();
    CuCmdRun r{ sizeof r };
    api->runState(self(), run, &r);
    g_ms += commands::Quiet::kMs + 40;
    CHECK(api->runState(self(), run, &r) == CU_CMD_OK && r.state == CU_CMD_RUN_OVER && api->runRows(self(), run, &row, 1) == 1);
    return row;
}
uint64_t byProcess()
{
    static const bool resolved = (audio::resolveOffline(), true);
    const CuAudioProcessAt which{ 1, 0 };
    uint64_t row = 0;
    g_processes = resolved ? 1 : 0;
    CHECK(audio::dropProcesses(self(), &which, 1, "Reverse") == CU_ARR_OK && audio::processState(self(), &row) == CU_ARR_OK);
    return row;
}
uint64_t byService()
{
    push("Import");
    arrange::rowMade("one", "Import");
    CuArrRow row{ sizeof row };
    CHECK(arrange::editRowList(self(), &row, 1) >= 1);
    return row.row;
}

int stateOf(uint64_t row) { return arrange::editRowState(self(), row); }
uint64_t numberOnTop() { CuArrRow row{ sizeof row }; return arrange::editRowList(self(), &row, 1) > 0 ? row.row : 0; }

void testKind(uint64_t (*make)())
{
    // no other project: each of the three that asks for a row by its number
    uint64_t row = make();
    CHECK(row && numberOnTop() == row && stateOf(row) == CU_ARR_ROW_NEWEST);
    CHECK(arrange::editRowUndo(self(), row) == CU_ARR_OK && stateOf(row) == CU_ARR_ROW_UNDONE && !next(false));
    row = make();
    CHECK(row && arrange::editRowsUndo(self(), row) == CU_ARR_OK && !next(false));
    row = make();
    push("His");
    int undone = 0;
    CHECK(stateOf(row) == CU_ARR_ROW_OTHER && numberOnTop() == 0 && arrange::editRowUndo(self(), row) == CU_ARR_NOT_NEWEST && arrange::editRowsUndo(self(), row) == CU_ARR_NOT_NEWEST);
    CHECK(arrange::editRowsUndoAll(self(), row, &undone) == CU_ARR_OK && undone == 2 && !next(false));

    // another one is active in between
    for (int (*undo)(const CuHost*, uint64_t) : { &arrange::editRowUndo, &arrange::editRowsUndo }) {
        row = make();
        open(1);
        const uint64_t there = make();
        CHECK(there && stateOf(there) == CU_ARR_ROW_NEWEST && stateOf(row) == CU_ARR_GONE && undo(self(), row) == CU_ARR_GONE);
        open(0);
        CHECK(numberOnTop() == row && stateOf(row) == CU_ARR_ROW_NEWEST && stateOf(there) == CU_ARR_GONE && undo(self(), there) == CU_ARR_GONE);
        CHECK(undo(self(), row) == CU_ARR_OK && !next(false));
        open(1);
        CHECK(undo(self(), there) == CU_ARR_OK && !next(false));
        open(0);
    }

    // closed and opened again: another key, and an address may come again
    row = make();
    g_song->key = ++g_key;
    CHECK(stateOf(row) == CU_ARR_GONE && numberOnTop() == 0 && arrange::editRowsUndo(self(), row) == CU_ARR_GONE && next(false));
    g_song->history.clear();

    // no key: for this visit
    g_keys = false;
    row = make();
    CHECK(row && stateOf(row) == CU_ARR_ROW_NEWEST);
    open(0);
    CHECK(stateOf(row) == CU_ARR_GONE && numberOnTop() == 0);
    g_song->history.clear();
    g_keys = true;
}

} // namespace

int main()
{
    testKind(byCommand);
    testKind(byProcess);
    testKind(byService);
    std::printf("service_rows selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
