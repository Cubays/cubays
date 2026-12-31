// Offline selftest of projectdata.cpp on Cubase's project writer: which project the data belongs to before, during and after
// a save or a Back up Project, with real files in a temporary folder. Cubase and the hook engine are stand-ins: a save calls
// the detour that projectdata.cpp installed. Exit code 0 = all passed.
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "model.h"
#include "projectdata.h"
#include "projectdata_logic.h"
#include "runtime.h"
#include "symbols.h"

using namespace cucu;
using namespace cucu::pdata;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {

using SaveFn = bool(__fastcall*)(void* app, void* doc, void* path);

int g_rootA = 0, g_rootB = 0, g_rootC = 0;          // projects
std::set<void*> g_open = { &g_rootA, &g_rootB };    // the open ones
void* g_root = &g_rootA;                            // the active one
std::wstring g_file;                                // its path as Cubase has it
cb::DocKind g_doc = cb::DocKind::Active;            // the document the next save writes
void* g_docRoot = nullptr;                          // its project, when that is another open one
std::map<void*, std::wstring> g_files;              // the paths of the open projects that are not active
bool g_writeOk = true, g_workerMapped = true;
std::wstring g_redirect;                            // unstable mode: written here instead
SaveFn g_detour = nullptr;
std::function<void()> g_tick;
std::wstring g_data;
int g_events = 0;                                   // CU_EVENT_PROJECT_FILE_CHANGED

// writeAtomic, repeated: Windows can refuse a file for some ms while a virus scanner reads it.
bool put(const std::wstring& path, const std::string& text)
{
    for (int i = 0; i < 50; ++i, Sleep(10)) if (writeAtomic(path, text)) return true;
    return false;
}

bool __fastcall cubaseWrites(void*, void*, void* path)
{
    if (!g_writeOk) return false;
    if (!g_redirect.empty()) (g_doc == cb::DocKind::OtherProject ? g_files[g_docRoot] : g_file) = g_redirect;
    return put(g_redirect.empty() ? *static_cast<std::wstring*>(path) : g_redirect, "saved");
}

bool save(std::wstring dst, cb::DocKind kind = cb::DocKind::Active)
{
    g_doc = kind;
    int doc = 0;
    return g_detour(nullptr, &doc, &dst);
}

// Save As / Save New Version: Cubase names the new file before it writes it.
bool saveAs(const std::wstring& dst) { g_file = dst; return save(dst); }
bool saveOther(void* root, const std::wstring& dst)     // of an open project that is not active
{
    g_docRoot = root;
    g_files[root] = dst;
    return save(dst, cb::DocKind::OtherProject);
}

// About a second of the core's ticker.
void ticks() { for (int i = 0; i < 32; ++i) g_tick(); }

// Cubase's Back up Project, found on the stack by its address: the document gets the backup's path, is written, and gets its
// own path back when the project stays active. `gap` runs between the write and that.
__declspec(noinline) bool backupProject(const std::wstring& dst, bool keepActive, cb::DocKind kind, const std::function<void()>& gap)
{
    std::wstring& file = kind == cb::DocKind::Active ? g_file : g_files[g_docRoot];
    const std::wstring own = file;
    file = dst;
    volatile bool ok = save(dst, kind);
    gap();
    if (keepActive || !ok) file = own;
    return ok;
}

uintptr_t workerAddress()
{
    auto p = reinterpret_cast<const BYTE*>(&backupProject);
    if (*p == 0xE9) p += 5 + *reinterpret_cast<const INT32*>(p + 1);        // an incremental link's jump
    return reinterpret_cast<uintptr_t>(p);
}

// Repeated for the reason given at put().
int set(const char* json, int place = CU_PROJECT_LOCAL)
{
    int r = projectdata::set("mod", place, "k", json);
    for (int i = 0; i < 50 && r == CU_PD_IO; ++i, Sleep(10)) r = projectdata::set("mod", place, "k", json);
    return r;
}
std::string get(int place = CU_PROJECT_LOCAL)
{
    char buf[64]{};
    int n = projectdata::get("mod", place, "k", buf, sizeof buf);
    return n < 0 ? "error " + std::to_string(n) : buf;
}
bool both(const char* json) { return get() == json && get(CU_PROJECT_SHARED) == json; }
// What the project at `file` holds: opened, read and closed again.
bool holdsAt(const std::wstring& file, const char* json)
{
    static int viewer = 0;
    void* root = g_root;
    const std::wstring own = g_file;
    g_files[root] = own;
    g_root = &viewer;
    g_file = file;
    const bool ok = both(json);
    g_root = root;
    g_file = own;
    get();
    return ok;
}

} // namespace

namespace cucu {
bool onUiThread() { return true; }
bool callGuarded(const std::string*, const char*, GuardedFn fn, void* ctx, bool) { fn(ctx); return true; }
int addTicker(std::function<void()> fn, const char*) { g_tick = std::move(fn); return 1; }
void removeTicker(int) {}
void logWrite(Level level, const char*, const char* fmt, ...)
{
    if (level < Level::Error) return;
    va_list args;
    va_start(args, fmt);
    std::printf("core error: ");
    std::vprintf(fmt, args);
    std::printf("\n");
    va_end(args);
}
std::string narrow(const std::wstring& w) { return utf8(w); }
std::wstring dataDir() { return g_data; }
namespace model { void notifyOwner(const std::string&, CuEvent ev) { if (ev == CU_EVENT_PROJECT_FILE_CHANGED) ++g_events; } }
namespace sym {
uintptr_t get(const char* name)
{
    if (!std::strcmp(name, "PCubaseApplication::saveArrangement")) return (uintptr_t)&cubaseWrites;
    return g_workerMapped && !std::strcmp(name, "PCubaseApplication::backupProject") ? workerAddress() : 0;
}
}
namespace hooks {
bool install(uintptr_t target, void* detour, void** orig, const char*)
{
    *orig = (void*)target;
    g_detour = (SaveFn)detour;
    return true;
}
bool coreHookEnabled(uintptr_t) { return true; }
}
namespace cb {
bool projectFileAvailable() { return true; }
void* activeRoot() { return g_root; }
bool projectFile(void* root, std::wstring& path)
{
    path = root == g_root ? g_file : g_files[root];
    return root && !path.empty();
}
bool activeProjectFile(std::wstring& path) { return projectFile(g_root, path); }
__if_exists(ProjectPath) {                          // only in a core with cubays.exp.project
ProjectPath activeProjectPath(std::wstring& path) { return activeProjectFile(path) ? ProjectPath::File : ProjectPath::None; }
}
bool fnpathFile(void* p, std::wstring& path) { path = *static_cast<std::wstring*>(p); return true; }
DocKind documentKind(void*, void** root)
{
    if (root) *root = g_doc == DocKind::OtherProject ? g_docRoot : nullptr;
    return g_doc;
}
__if_exists(projectOpen) {
bool projectOpen(void* root) { return g_open.count(root) != 0; }
}
}
} // namespace cucu

int main()
{
    wchar_t tmp[MAX_PATH]{};
    const DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (!n || n >= MAX_PATH) return 1;
    const std::wstring dir = join(tmp, L"cubays-pdhook-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    if (!CreateDirectoryW(dir.c_str(), nullptr)) return 1;
    g_data = join(dir, L"data");
    auto at = [&](const wchar_t* folder, const wchar_t* name) { return join(join(dir, folder), name); };
    const std::wstring song = at(L"song", L"a.cpr"), plain = at(L"plain", L"a.cpr");
    CHECK(put(song, "a") && put(plain, "a"));
    projectdata::start();
    if (!g_detour || !g_tick) return 1;
    using cb::DocKind;

    // --- Back up Project, "Keep Current Project Active" on: nothing changes for the open project ---
    g_file = song;
    CHECK(set("1") == CU_PD_OK && set("1", CU_PROJECT_SHARED) == CU_PD_OK && both("1"));
    ticks();
    const std::wstring b0 = at(L"backup0", L"a.cpr"), b1 = at(L"backup1", L"a.cpr");
    CHECK(backupProject(b0, true, DocKind::Active, [] {}));                 // nothing looks before the path is back
    ticks();
    CHECK(g_events == 0 && set("0") == CU_PD_OK && set("0", CU_PROJECT_SHARED) == CU_PD_OK);
    CHECK(holdsAt(b0, "1") && holdsAt(song, "0"));
    CHECK(set("1") == CU_PD_OK && set("1", CU_PROJECT_SHARED) == CU_PD_OK);
    auto gap = [&] {                                                        // the backup is written, its path still set
        ticks();
        CHECK(g_events == 0 && both("1") && set("9") == CU_PD_BUSY);
        CHECK(projectdata::remove("mod", CU_PROJECT_LOCAL, "k") == CU_PD_BUSY && projectdata::clear("mod", true) == projectdata::kBusy);
    };
    CHECK(backupProject(b1, true, DocKind::Active, gap));
    ticks();
    CHECK(g_events == 0 && both("1"));
    CHECK(set("2") == CU_PD_OK && set("2", CU_PROJECT_SHARED) == CU_PD_OK);
    CHECK(holdsAt(b1, "1") && holdsAt(song, "2"));                          // the copy has the data of its time
    CHECK(save(song) && both("2"));
    ticks();
    CHECK(g_events == 0);
    const std::wstring b7 = at(L"backup7", L"a-01.cpr");                    // unstable mode
    g_redirect = b7;
    CHECK(backupProject(at(L"backup7", L"a.cpr"), true, DocKind::Active, ticks));
    g_redirect.clear();
    CHECK(both("2") && holdsAt(b7, "2") && g_events == 0);
    // It fails.
    g_writeOk = false;
    CHECK(!backupProject(at(L"backup3", L"a.cpr"), true, DocKind::Active, ticks));
    g_writeOk = true;
    ticks();
    CHECK(g_events == 0 && both("2"));

    // --- Off: the open project is the backup, once Back up Project has returned ---
    const std::wstring b4 = at(L"backup4", L"a.cpr");
    CHECK(backupProject(b4, false, DocKind::Active, [&] { ticks(); CHECK(g_events == 0 && set("9") == CU_PD_BUSY); }));
    ticks();
    CHECK(g_events == 1 && both("2") && set("4") == CU_PD_OK && set("4", CU_PROJECT_SHARED) == CU_PD_OK);
    CHECK(holdsAt(song, "2") && holdsAt(b4, "4"));

    // --- A project without data ---
    g_root = &g_rootB;
    g_file = plain;
    g_events = 0;
    ticks();
    const std::wstring b5 = at(L"backup5", L"a.cpr");
    CHECK(backupProject(b5, true, DocKind::Active, ticks));
    ticks();
    CHECK(g_events == 0 && get() == "error " + std::to_string(CU_PD_NOT_FOUND));
    CHECK(set("5") == CU_PD_OK && fileExists(idFilePath(parentOf(plain))) && !fileExists(idFilePath(parentOf(b5))));

    // --- Back up Project from the window of an open project that is not the active one: its own data or none ---
    const std::string none = "error " + std::to_string(CU_PD_NOT_FOUND);
    const std::wstring p1 = at(L"open", L"p1.cpr"), p2 = at(L"open", L"p2.cpr");
    CHECK(put(p1, "p1") && put(p2, "p2"));
    auto activate = [&](void* root, const std::wstring& file) {
        if (g_root) g_files[g_root] = g_file;
        g_root = root;
        g_file = file;
        ticks();
        g_events = 0;
    };
    auto open = [&](void* root, const std::wstring& file) {                 // the one that was there is closed
        g_open.erase(root);
        if (g_root == root) g_root = nullptr;
        ticks();
        g_open.insert(root);
        activate(root, file);
    };
    auto fill = [&](const char* json) { return set(json) == CU_PD_OK && set(json, CU_PROJECT_SHARED) == CU_PD_OK; };
    int backups = 0;
    // The backup's file; the active project's id, data and file stay.
    auto backupOther = [&](void* root, bool keep) {
        const std::wstring dst = join(join(dir, L"other" + std::to_wstring(++backups)), L"p.cpr");
        std::string id, id2;
        const std::string was = get();
        readFile(idFilePath(parentOf(p1)), id);
        g_docRoot = root;
        const bool ok = backupProject(dst, keep, DocKind::OtherProject, ticks);
        ticks();
        readFile(idFilePath(parentOf(p1)), id2);
        CHECK(ok && g_events == 0 && id == id2 && get() == was);
        return dst;
    };
    // `file` when it is opened: both places empty.
    auto empty = [&](const std::wstring& file) { return holdsAt(file, none.c_str()); };
    open(&g_rootB, p2);
    CHECK(fill("22"));
    open(&g_rootA, p1);
    CHECK(fill("11"));
    CHECK(holdsAt(backupOther(&g_rootB, true), "22"));
    const std::wstring moved = backupOther(&g_rootB, false);                // not kept: that project is the backup from now on
    CHECK(holdsAt(p2, "22"));
    activate(&g_rootB, moved);
    CHECK(both("22") && fill("23") && holdsAt(p2, "22") && holdsAt(p1, "11"));
    open(&g_rootB, p2);
    activate(&g_rootA, p1);
    CHECK(empty(backupOther(&g_rootC, true)) && empty(backupOther(nullptr, true)));     // not known; no project at all
    const std::wstring p0 = at(L"open", L"p0.cpr");
    CHECK(put(p0, "p0"));
    open(&g_rootB, p0);                                                     // the active one has data, the other has none
    activate(&g_rootA, p1);
    CHECK(empty(backupOther(&g_rootB, true)));
    open(&g_rootB, p2);                                                     // the other way round
    CHECK(put(at(L"none", L"a.cpr"), "a"));
    open(&g_rootA, at(L"none", L"a.cpr"));
    CHECK(holdsAt(backupOther(&g_rootB, true), "22"));
    // Closed: its address says nothing about the next project there.
    activate(&g_rootB, p2);
    open(&g_rootA, p1);
    g_open.erase(&g_rootB);
    ticks();
    g_open.insert(&g_rootB);
    CHECK(empty(backupOther(&g_rootB, true)));
    // The active project was saved over its file.
    const std::wstring p3 = at(L"open", L"p3.cpr");
    CHECK(put(p3, "p3"));
    open(&g_rootB, p3);
    CHECK(fill("33"));
    activate(&g_rootA, p1);
    CHECK(saveAs(p3) && both("11"));
    ticks();
    g_events = 0;
    CHECK(empty(backupOther(&g_rootB, true)));
    activate(&g_rootB, p3);                                                 // also after a look at it
    activate(&g_rootA, p3);
    CHECK(empty(backupOther(&g_rootB, true)));
    // Saved from its own window: Save keeps its data, Save As / Save New Version take a copy along. The active project's stay.
    open(&g_rootB, p2);
    open(&g_rootA, p1);
    g_docRoot = &g_rootB;
    CHECK(saveOther(&g_rootB, p2) && save(at(L"open", L"p2.bak"), DocKind::OtherProject));
    ticks();
    CHECK(g_events == 0 && both("11") && holdsAt(p2, "22"));
    activate(&g_rootB, p2);
    activate(&g_rootA, p1);
    CHECK(holdsAt(backupOther(&g_rootB, true), "22"));
    const std::wstring p4 = at(L"open", L"p4.cpr");
    activate(&g_rootB, p2);
    activate(&g_rootA, p1);
    CHECK(saveOther(&g_rootB, p4));
    ticks();
    const std::wstring b8 = backupOther(&g_rootB, true);
    CHECK(g_events == 0 && both("11") && holdsAt(p2, "22") && holdsAt(p4, "22") && holdsAt(b8, "22"));
    activate(&g_rootB, p4);
    CHECK(both("22") && fill("44") && holdsAt(p2, "22"));
    activate(&g_rootA, p1);
    const std::wstring p5 = at(L"open", L"p5.cpr");                         // not known
    CHECK(saveOther(&g_rootC, p5) && empty(p5) && both("11"));
    g_writeOk = false;                                                      // fails: nothing is carried, its file stays
    g_docRoot = &g_rootB;
    const std::wstring p6 = at(L"open", L"p6.cpr");
    activate(&g_rootB, p4);
    activate(&g_rootA, p1);
    CHECK(!saveOther(&g_rootB, p6));
    g_writeOk = true;
    ticks();
    CHECK(put(p6, "p6") && empty(p6) && both("11"));
    activate(&g_rootB, p4);
    activate(&g_rootA, p1);
    CHECK(save(at(L"Project Templates", L"u.cpr"), DocKind::OtherProject)); // a template: no data, its file stays
    CHECK(empty(at(L"Project Templates", L"u.cpr")));
    activate(&g_rootB, p4);
    activate(&g_rootA, p1);
    CHECK(saveOther(&g_rootB, p1));                                         // over the active one's file: the data is the file's
    CHECK(both("44"));
    ticks();
    CHECK(g_events == 0 && both("44"));

    // In unstable mode it is written somewhere else.
    const std::wstring u = at(L"unstable", L"u.cpr"), x = at(L"unstable", L"x.cpr"), x1 = at(L"unstable", L"x-01.cpr");
    CHECK(put(u, "u") && put(x, "x"));
    open(&g_rootB, x);
    CHECK(fill("50"));
    open(&g_rootB, u);
    CHECK(fill("51"));
    open(&g_rootA, song);
    g_redirect = x1;
    CHECK(saveOther(&g_rootB, x));
    g_redirect.clear();
    CHECK(holdsAt(x, "50") && holdsAt(x1, "51"));
    activate(&g_rootB, x1);
    CHECK(both("51"));
    // Moved to its backup, then saved there without having been active; its old file is another project's by then.
    activate(&g_rootA, song);
    const std::wstring b9 = backupOther(&g_rootB, false);
    open(&g_rootC, x1);
    CHECK(fill("52"));
    activate(&g_rootA, song);
    CHECK(saveOther(&g_rootB, b9) && holdsAt(b9, "51") && holdsAt(x1, "52"));

    // --- The other saves ---
    open(&g_rootA, song);
    CHECK(save(song) && save(at(L"other", L"a.cpr"), DocKind::OtherProject) && save(at(L"Project Templates", L"t.cpr")));
    ticks();
    CHECK(g_events == 0 && both("2") && !fileExists(idFilePath(at(L"Project Templates", L""))));
    const std::wstring as = at(L"as", L"b.cpr"), as1 = at(L"as", L"b-01.cpr"), as2 = at(L"as", L"b-02.cpr");
    CHECK(saveAs(as));                                                      // Save As
    ticks();
    CHECK(g_events == 1 && both("2") && set("6") == CU_PD_OK && set("6", CU_PROJECT_SHARED) == CU_PD_OK && holdsAt(song, "2"));
    CHECK(saveAs(as1));                                                     // Save New Version
    ticks();
    CHECK(g_events == 2 && both("6"));
    g_redirect = as2;                                                       // unstable mode
    CHECK(save(as1));
    g_redirect.clear();
    ticks();
    CHECK(g_events == 3 && both("6") && holdsAt(as2, "6"));
    open(&g_rootB, at(L"new", L"n.cpr"));                                   // a new project, first save
    CHECK(set("7") == CU_PD_NO_PROJECT);
    g_events = 0;
    CHECK(save(g_file));
    ticks();
    CHECK(g_events == 1 && set("7") == CU_PD_OK && get() == "7");

    // --- The gap: Cubase names the new file, lets timers and mods run, then writes ---
    for (int look = 0; look < 3; ++look) {
        const std::wstring v = join(join(dir, L"gap"), L"v" + std::to_wstring(look));
        const std::wstring v0 = v + L".cpr", v1 = v + L"-01.cpr", v2 = v + L"-02.cpr";
        const char* const value = look == 2 ? "72" : "70";
        CHECK(put(v0, "v"));
        open(&g_rootA, v0);
        CHECK(fill("70"));
        auto gapLook = [&] {
            if (look == 0) ticks();
            else if (look == 1) CHECK(get() != none);                       // a mod asks: the data so far
            else CHECK(fill("72"));                                         // a mod writes: stored with the old file, and taken along
        };
        g_file = v1;                                                        // Save New Version
        gapLook();
        CHECK(g_events == 0 && save(v1));
        ticks();
        CHECK(g_events == 1 && both(value) && fill("71") && holdsAt(v0, value));
        g_file = v2;                                                        // the write fails
        ticks();
        CHECK(both("71"));
        g_writeOk = false;
        CHECK(!save(v2));
        g_writeOk = true;
        ticks();
        CHECK(both("71"));                                                  // also while Cubase still names the new file
        g_file = v1;
        ticks();
        CHECK(g_events == 1 && both("71"));
        g_file = v0;                                                        // Save As over a file with data of its own
        gapLook();
        CHECK(g_events == 1 && save(v0));
        ticks();
        CHECK(g_events == 2 && both(look == 2 ? "72" : "71") && holdsAt(v1, look == 2 ? "72" : "71"));
    }
    // The first value of all, set in the gap.
    const std::wstring bare = at(L"gap", L"bare.cpr"), bare1 = at(L"gap", L"bare-01.cpr");
    CHECK(put(bare, "b"));
    open(&g_rootA, bare);
    g_file = bare1;
    CHECK(fill("60") && save(bare1));
    ticks();
    CHECK(g_events == 1 && both("60") && holdsAt(bare, "60"));
    open(&g_rootB, L"");
    g_file = at(L"gap", L"first.cpr");                                      // a first save: no project until it is written
    ticks();
    CHECK(set("1") == CU_PD_NO_PROJECT && get() == "error " + std::to_string(CU_PD_NO_PROJECT) && g_events == 0 && save(g_file));
    ticks();
    CHECK(g_events == 1 && empty(g_file) && set("1") == CU_PD_OK);
    // Over a file that is there: not its own before the write, and nothing of it is touched when that fails.
    const std::wstring there = at(L"gap", L"there.cpr"), there1 = at(L"gap", L"there-01.cpr");
    CHECK(put(there, "t"));
    open(&g_rootB, there);
    CHECK(fill("90"));
    for (int i = 0; i < 2; ++i) {
        open(&g_rootB, L"");
        g_file = there;
        ticks();
        CHECK(g_events == 0 && set("91") == CU_PD_NO_PROJECT && set("91", CU_PROJECT_SHARED) == CU_PD_NO_PROJECT);
        g_writeOk = i != 0;
        g_redirect = i ? there1 : L"";                                      // unstable mode: nothing of it goes there either
        CHECK(save(there) == (i != 0));
        g_writeOk = true;
        g_redirect.clear();
        ticks();
        CHECK(g_events == i && holdsAt(there, "90"));
    }
    CHECK(g_file == there1 && both(none.c_str()));

    // --- A missing file in the folder: renamed, or another project's ---
    const std::wstring old = at(L"names", L"old.cpr"), fresh = at(L"names", L"fresh.cpr"), next = at(L"names", L"next.cpr");
    CHECK(put(old, "o"));
    open(&g_rootB, old);
    CHECK(fill("30"));
    open(&g_rootB, L"");
    CHECK(removeFile(old) && saveAs(fresh));                                // deleted; a new project is saved beside it
    ticks();
    CHECK(both(none.c_str()));
    activate(&g_rootA, song);
    activate(&g_rootB, fresh);
    CHECK(both(none.c_str()));
    CHECK(put(old, "o"));
    open(&g_rootA, old);                                                    // renamed while it is open
    CHECK(both("30") && MoveFileW(old.c_str(), next.c_str()));
    activate(&g_rootB, fresh);
    CHECK(both(none.c_str()));                                              // known before
    open(&g_rootB, fresh);
    CHECK(both(none.c_str()));                                              // just opened
    open(&g_rootB, next);
    CHECK(both(none.c_str()));
    activate(&g_rootA, old);
    CHECK(both("30"));
    open(&g_rootA, song);
    open(&g_rootB, next);                                                   // no project has it open any more: renamed
    CHECK(both("30"));

    // The file renamed outside while the project is open.
    const std::wstring gone = at(L"gap", L"gone.cpr"), away = at(L"gap", L"away.cpr");
    CHECK(put(gone, "g"));
    open(&g_rootB, gone);
    CHECK(fill("80") && MoveFileW(gone.c_str(), away.c_str()));
    ticks();
    CHECK(both("80") && g_events == 0 && MoveFileW(away.c_str(), gone.c_str()));
    ticks();
    CHECK(both("80") && g_events == 0);
    CHECK(MoveFileW(gone.c_str(), away.c_str()));                           // also over a switch away and back
    activate(&g_rootA, bare1);
    activate(&g_rootB, gone);
    CHECK(both("80") && MoveFileW(away.c_str(), gone.c_str()));

    // --- Back up Project's worker is not mapped: read as a Save As, right again when Cubase sets the path back ---
    open(&g_rootA, song);
    g_workerMapped = false;
    CHECK(backupProject(at(L"backup6", L"a.cpr"), true, DocKind::Active, [] {}));
    CHECK(both("2") && set("8") == CU_PD_OK && set("8", CU_PROJECT_SHARED) == CU_PD_OK && holdsAt(song, "8"));
    projectdata::stop();

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);                                   // only the folder made above
    std::printf("projectdata hook selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
