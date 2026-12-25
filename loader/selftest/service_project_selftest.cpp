// Offline selftest of cubays.exp.project: the real service (service_project.cpp) on the real project writer hook and path
// state (projectdata.cpp), with real files in a temporary folder. Cubase, the model and the hook engine are stand-ins: a
// save calls the detour that projectdata.cpp installed. Exit code 0 = all passed.
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <cubays/service_project.h>
#include "pluginterfaces/base/iupdatehandler.h"
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "model.h"
#include "projectdata.h"
#include "projectdata_logic.h"
#include "runtime.h"
#include "service_logic.h"
#include "service_project_logic.h"
#include "symbols.h"

namespace cucu::service { extern const Desc kProjectService; }
using namespace cucu;
using namespace cucu::pdata;
using cucu::service::kProjectService;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {

using SaveFn = bool(__fastcall*)(void* app, void* doc, void* path);

// The stand-in Cubase.
struct Fake {
    bool reads = true;                              // project reads verified on this build
    int rootA = 0, rootB = 0;                       // two open projects
    void* root = &rootA;                            // the active one
    std::wstring file;                              // its path as Cubase has it
    std::wstring title = L"版本";                   // its name as Cubase shows it; empty: it cannot be read
    cb::ProjectPath noFile = cb::ProjectPath::None; // what an empty `file` means
    uint64_t activation = 1;                        // 0: not announced yet
    cb::DocKind doc = cb::DocKind::Active;          // the document the next save writes
    void* docRoot = nullptr;                        // its project, when it is another open one
    std::map<void*, std::wstring> files;            // the paths of the others
    void* closed = nullptr;                         // no longer in Cubase's list of open projects
    bool detachable = true, listens = true;         // listeners can be used on this build; Cubase takes one
    std::multimap<void*, Steinberg::IDependent*> listeners;     // object -> who hears of its end
    std::vector<std::pair<void*, size_t>> cancelled;            // cancelDeferredUpdates: the object, its listeners at that moment
    std::vector<void*> alive;                                   // removeDependentAlive: the object
    bool writerMapped = true, hookInstalls = true, hookEnabled = true;
    SaveFn detour = nullptr;
    std::function<void()> duringSave;
} g_cb;
DWORD g_ui = GetCurrentThreadId();
CuHost g_a{}, g_b{};                                // two mods
std::wstring g_data;

// writeAtomic, repeated: Windows can refuse a file for some ms while a virus scanner reads it.
bool put(const std::wstring& path, const std::string& text)
{
    for (int i = 0; i < 50; ++i, Sleep(10)) if (writeAtomic(path, text)) return true;
    return false;
}

bool __fastcall cubaseWrites(void*, void*, void* path)
{
    if (g_cb.duringSave) g_cb.duringSave();
    if (path) put(*static_cast<std::wstring*>(path), "saved " + std::to_string(GetTickCount64()));
    return true;
}

// Cubase writes `dst` (nullptr: a path the core cannot read) from the document `kind`, through the installed hook if any.
void save(const std::wstring* dst, cb::DocKind kind = cb::DocKind::Active)
{
    g_cb.doc = kind;
    if (dst && kind == cb::DocKind::OtherProject) g_cb.files[g_cb.docRoot] = *dst;
    int doc = 0;
    (g_cb.detour ? g_cb.detour : &cubaseWrites)(nullptr, &doc, const_cast<std::wstring*>(dst));
}

// Cubase's Back up Project, found on the stack by its address: the active project has the backup's path from before the
// write until after `gap`, and keeps it when the project does not stay active.
__declspec(noinline) bool backupProject(const std::wstring& dst, bool keepActive, const std::function<void()>& gap)
{
    const std::wstring own = g_cb.file;
    g_cb.file = dst;
    save(&dst);
    gap();
    volatile bool keep = keepActive;
    if (keep) g_cb.file = own;
    return keep;
}

uintptr_t workerAddress()
{
    auto p = reinterpret_cast<const BYTE*>(&backupProject);
    if (*p == 0xE9) p += 5 + *reinterpret_cast<const INT32*>(p + 1);        // an incremental link's jump
    return reinterpret_cast<uintptr_t>(p);
}

const void* query(const CuHost*, const char* name, uint32_t v)
{
    std::string why;
    const auto& d = kProjectService;
    return !std::strcmp(name, d.name) && v == d.abiVersion ? d.init(why) : nullptr;
}

// A project object ends: whoever listens is told, then its address is free for another one.
void ends(void* root, Steinberg::int32 message = Steinberg::IDependent::kDestroyed)
{
    std::vector<Steinberg::IDependent*> told;
    for (auto [it, end] = g_cb.listeners.equal_range(root); it != end; ++it) told.push_back(it->second);
    for (auto* l : told) l->update(static_cast<Steinberg::FUnknown*>(root), message);
}

// A snapshot struct as a later 1.x core would have it.
struct Grown { uint32_t structSize, reserved; uint64_t activation, revision, more; };

} // namespace

namespace cucu {
bool onUiThread() { return GetCurrentThreadId() == g_ui; }
bool liveHostId(const CuHost* h, std::string& id)
{
    if (h != &g_a && h != &g_b) return false;
    id = h == &g_a ? "first" : "second";
    return true;
}
bool callGuarded(const std::string*, const char*, GuardedFn fn, void* ctx, bool) { fn(ctx); return true; }
int addTicker(std::function<void()>, const char*) { return 1; }
void removeTicker(int) {}
void logWrite(Level, const char*, const char*, ...) {}
std::string narrow(const std::wstring& w) { return utf8(w); }
std::wstring dataDir() { return g_data; }
namespace model {
uint64_t projectActivation(void* root) { return root == g_cb.root ? g_cb.activation : 0; }
void notifyOwner(const std::string&, CuEvent) {}
}
namespace sym {
uintptr_t get(const char* name)
{
    if (!std::strcmp(name, "PCubaseApplication::backupProject")) return workerAddress();
    return g_cb.writerMapped && !std::strcmp(name, "PCubaseApplication::saveArrangement") ? (uintptr_t)&cubaseWrites : 0;
}
}
namespace hooks {
bool install(uintptr_t target, void* detour, void** orig, const char*)
{
    if (!g_cb.hookInstalls) return false;
    *orig = (void*)target;
    g_cb.detour = (SaveFn)detour;
    return true;
}
bool coreHookEnabled(uintptr_t target) { return target == (uintptr_t)&cubaseWrites && g_cb.detour && g_cb.hookEnabled; }
}
namespace cb {
bool projectFileAvailable() { return g_cb.reads; }
void* activeRoot() { return g_cb.root; }
ProjectPath activeProjectPath(std::wstring& path)
{
    path = g_cb.file;
    return path.empty() ? g_cb.noFile : ProjectPath::File;
}
bool activeProjectFile(std::wstring& path) { return activeProjectPath(path) == ProjectPath::File; }
bool projectFile(void* root, std::wstring& path)
{
    if (root == g_cb.root) return activeProjectFile(path);
    path = g_cb.files[root];
    return !path.empty();
}
bool fnpathFile(void* p, std::wstring& path)
{
    path = p ? *static_cast<std::wstring*>(p) : std::wstring();
    return !path.empty();
}
bool projectOpen(void* root) { return root != g_cb.closed; }
bool projectName(void* root, std::wstring& name) { name = root == g_cb.root ? g_cb.title : L"another one"; return !name.empty(); }
bool dependentsDetachable() { return g_cb.detachable; }
bool addDependent(void* object, void* listener)
{
    if (g_cb.listens) g_cb.listeners.emplace(object, static_cast<Steinberg::IDependent*>(listener));
    return g_cb.listens;
}
bool removeDependentSafe(void* listener)
{
    std::erase_if(g_cb.listeners, [&](const auto& e) { return e.second == listener; });
    return true;
}
bool removeDependentAlive(void* object, void* listener) { g_cb.alive.push_back(object); return removeDependentSafe(listener); }
int cancelDeferredUpdates(void* object) { g_cb.cancelled.push_back({ object, g_cb.listeners.count(object) }); return 0; }
DocKind documentKind(void*, void** root)
{
    if (root) *root = g_cb.doc == DocKind::OtherProject ? g_cb.docRoot : nullptr;
    return g_cb.doc;
}
}
} // namespace cucu

int main()
{
    g_a.apiVersion = CUBAYS_API_VERSION;
    g_a.structSize = sizeof g_a;
    CHECK(!cuGetProjectApi(&g_a));                          // a core without services
    g_a.service = query;
    g_b = g_a;
    g_cb.reads = false;
    CHECK(!cuGetProjectApi(&g_a));
    g_cb.reads = true;
    const CuProjectApi* api = cuGetProjectApi(&g_a);
    if (!CU_SVC_HAS_FN(CuProjectApi, api, activation) || !CU_SVC_HAS_FN(CuProjectApi, api, activeFile) ||
        !CU_SVC_HAS_FN(CuProjectApi, api, snapshot) || !CU_SVC_HAS_FN(CuProjectApi, api, matches) ||
        !CU_SVC_HAS_FN(CuProjectApi, api, key) || !CU_SVC_HAS_FN(CuProjectApi, api, name)) return 1;

    wchar_t tmp[MAX_PATH]{}, full[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (!n || n >= MAX_PATH) return 1;
    n = GetLongPathNameW(tmp, full, MAX_PATH);
    if (!n || n >= MAX_PATH) return 1;
    const std::wstring dir = join(full, L"cubays-project-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                        std::to_wstring(GetTickCount64()));
    if (!CreateDirectoryW(dir.c_str(), nullptr)) return 1;
    g_data = join(dir, L"data");
    const std::wstring song = join(dir, L"版本.cpr"), song2 = join(dir, L"版本-01.cpr"), other = join(dir, L"other.cpr");
    const std::wstring autosave = join(dir, L"版本.bak"), backup = join(join(dir, L"backup"), L"版本.cpr");
    const std::wstring templ = join(join(dir, L"Project Templates"), L"t.cpr");
    const std::string path = utf8(song), path2 = utf8(song2);
    CHECK(put(song, "a") && put(song2, "b") && put(other, "c"));
    g_cb.file = song;

    CuProjectSnapshot id{ sizeof id }, fresh{ sizeof fresh };
    uint64_t act = 0;
    uint32_t need = 0;
    std::vector<char> buf(path.size() + 1, '!');
    auto file = [&] { return api->activeFile(buf.data(), (uint32_t)buf.size(), &need); };
    auto snap = [&] { return api->snapshot(&g_a, &id); };
    auto holds = [&] { return api->matches(&g_a, &id, path.c_str()); };
    auto key = [&] {                                        // 0: no answer
        uint64_t k = 0;
        return api->key(&k) == CU_PROJECT_OK ? k : 0;
    };

    // --- Saves the core does not see: never OK, while the path still answers ---
    g_cb.writerMapped = false;
    projectdata::start();                                   // the writer is not mapped
    CHECK(snap() == CU_PROJECT_UNAVAILABLE && file() == CU_PROJECT_OK);
    g_cb.writerMapped = true;
    g_cb.hookInstalls = false;
    projectdata::start();                                   // the hook is refused
    CHECK(snap() == CU_PROJECT_UNAVAILABLE && file() == CU_PROJECT_OK);
    g_cb.hookInstalls = true;
    g_cb.hookEnabled = false;
    projectdata::start();                                   // created, but held or not enabled yet
    CHECK(snap() == CU_PROJECT_UNAVAILABLE && file() == CU_PROJECT_OK && api->activation(&act) == CU_PROJECT_OK);
    g_cb.hookEnabled = true;
    CHECK(snap() == CU_PROJECT_OK && holds() == CU_PROJECT_OK);
    g_cb.hookEnabled = false;                               // lost again: a held snapshot does not survive it
    CHECK(holds() == CU_PROJECT_UNAVAILABLE);
    g_cb.hookEnabled = true;
    CHECK(holds() == CU_PROJECT_STALE);

    // --- Activation and path, no file proof ---
    CHECK(api->activation(&act) == CU_PROJECT_OK && act == 1);
    CHECK(api->activation(nullptr) == CU_PROJECT_BAD_ARG);
    std::fill(buf.begin(), buf.end(), '!');
    CHECK(api->activeFile(nullptr, 1, &need) == CU_PROJECT_BAD_ARG && api->activeFile(nullptr, 0, nullptr) == CU_PROJECT_BAD_ARG);
    CHECK(api->activeFile(nullptr, 0, &need) == CU_PROJECT_SHORT && need == path.size() + 1);
    CHECK(api->activeFile(buf.data(), (uint32_t)path.size(), &need) == CU_PROJECT_SHORT && buf.front() == '!' && buf.back() == '!');
    CHECK(file() == CU_PROJECT_OK && !std::memcmp(buf.data(), path.c_str(), buf.size()));
    const std::wstring link = join(dir, L"alias.cpr");
    CHECK(snap() == CU_PROJECT_OK);
    if (CreateHardLinkW(link.c_str(), song.c_str(), nullptr)) {      // several links: a path, no proof
        CHECK(file() == CU_PROJECT_OK && !std::memcmp(buf.data(), path.c_str(), buf.size()));
        CHECK(holds() == CU_PROJECT_UNAVAILABLE);
        CHECK(removeFile(link) && holds() == CU_PROJECT_STALE);      // the refusal ended the snapshot
        Sleep(20);                                                   // the change time can follow a removed link a little later
    }
    g_cb.file = L"\\\\?\\" + song;                                   // not a drive path
    CHECK(file() == CU_PROJECT_UNAVAILABLE && snap() == CU_PROJECT_UNAVAILABLE && api->activation(&act) == CU_PROJECT_OK);
    g_cb.file = song;

    // --- Arguments and threads ---
    CHECK(snap() == CU_PROJECT_OK && id.revision && id.activation == 1);
    CuHost unknown{};
    CHECK(api->snapshot(&unknown, &fresh) == CU_PROJECT_BAD_ARG && api->snapshot(nullptr, &fresh) == CU_PROJECT_BAD_ARG &&
          api->snapshot(&g_a, nullptr) == CU_PROJECT_BAD_ARG && api->matches(&unknown, &id, path.c_str()) == CU_PROJECT_BAD_ARG);
    CHECK(api->matches(&g_a, nullptr, path.c_str()) == CU_PROJECT_BAD_ARG && api->matches(&g_a, &id, nullptr) == CU_PROJECT_BAD_ARG);
    for (const char* bad : { "", "relative.cpr", "C:/a/../b.cpr", "C:/a.cpr:stream.cpr", "C:/\xff.cpr", "//server/share/a.cpr", "C:/a.txt" })
        CHECK(api->matches(&g_a, &id, bad) == CU_PROJECT_BAD_ARG);
    std::string slash = path, upper = path;
    std::replace(slash.begin(), slash.end(), '\\', '/');
    upper.replace(upper.size() - 3, 3, "CPR");
    CHECK(api->matches(&g_a, &id, slash.c_str()) == CU_PROJECT_OK && api->matches(&g_a, &id, upper.c_str()) == CU_PROJECT_OK);
    CHECK(api->matches(&g_a, &id, path2.c_str()) == CU_PROJECT_DIFFERENT);
    {
        int rc[4]{};
        std::thread([&] {
            uint64_t a = 0;
            uint32_t r = 0;
            rc[0] = api->activation(&a);
            rc[1] = api->activeFile(nullptr, 0, &r);
            rc[2] = api->snapshot(&g_a, &fresh);
            rc[3] = api->matches(&g_a, &id, path.c_str());
        }).join();
        for (int r : rc) CHECK(r == CU_PROJECT_THREAD);
    }
    CHECK(api->snapshot(&g_b, &fresh) == CU_PROJECT_OK && fresh.revision != id.revision);
    CHECK(api->matches(&g_b, &fresh, path.c_str()) == CU_PROJECT_OK && holds() == CU_PROJECT_OK);
    CHECK(api->matches(&g_b, &id, path.c_str()) == CU_PROJECT_STALE);        // another mod's snapshot

    // --- Struct sizes: the mod's struct smaller or larger than the core's ---
    {
        struct { CuProjectSnapshot s; uint64_t tail; } big{ { sizeof big }, 91 };
        CHECK(api->snapshot(&g_a, &big.s) == CU_PROJECT_OK && big.s.structSize == sizeof big && big.tail == 91);
        CHECK(api->matches(&g_a, &big.s, path.c_str()) == CU_PROJECT_OK);
        CuProjectSnapshot bad = id;
        bad.structSize--;
        CHECK(api->matches(&g_a, &bad, path.c_str()) == CU_PROJECT_BAD_ARG && api->snapshot(&g_a, &bad) == CU_PROJECT_BAD_ARG);
        bad = id;
        bad.reserved = 1;
        CHECK(api->matches(&g_a, &bad, path.c_str()) == CU_PROJECT_BAD_ARG);
        bad = CuProjectSnapshot{ sizeof bad };                              // never filled
        CHECK(api->matches(&g_a, &bad, path.c_str()) == CU_PROJECT_BAD_ARG);

        using namespace cucu::service::project;                             // a later core, a mod built with the first version
        struct { CuProjectSnapshot s; uint64_t guard; } v1{ { sizeof(CuProjectSnapshot) }, 7 };
        uint64_t a = 0, r = 0;
        CHECK(writeSnapshot(reinterpret_cast<Grown*>(&v1.s), 5, 6) && v1.guard == 7 && v1.s.structSize == sizeof(CuProjectSnapshot));
        CHECK(readSnapshot(reinterpret_cast<const Grown*>(&v1.s), a, r) && a == 5 && r == 6);
        Grown grown{ sizeof grown };
        CHECK(writeSnapshot(&grown, 8, 9) && readSnapshot(&grown, a, r) && a == 8 && r == 9);
        CHECK(kSnapshotV1 == 24);
    }

    // --- Which saves end a snapshot; none changes the key ---
    using cb::DocKind;
    CHECK(g_cb.listeners.empty());                                          // nothing listens before a mod asks for a key
    const uint64_t keyA = key();
    uint64_t keyInside = 0;
    CHECK(keyA > 0 && g_cb.listeners.size() == 1);
    CHECK(snap() == CU_PROJECT_OK);
    int inside = 0, insideFile = 0;
    g_cb.duringSave = [&] { inside = holds(); insideFile = file(); keyInside = key(); };
    save(&autosave);
    CHECK(inside == CU_PROJECT_BUSY && insideFile == CU_PROJECT_BUSY);       // asked during a save: wait, nothing lost
    CHECK(keyInside == keyA);                                               // the key does not depend on the file
    g_cb.duringSave = nullptr;
    CHECK(holds() == CU_PROJECT_OK);
    save(&backup, DocKind::Copy);
    CHECK(holds() == CU_PROJECT_OK);
    auto inGap = [&] {                                                      // written, the backup's path still set
        CHECK(holds() == CU_PROJECT_BUSY && snap() == CU_PROJECT_BUSY && file() == CU_PROJECT_BUSY && key() == keyA);
        CHECK(api->name(nullptr, 0, &need) == CU_PROJECT_BUSY);             // Cubase would give the backup's name
    };
    CHECK(backupProject(backup, true, inGap));                              // it writes the active project's own document
    CHECK(file() == CU_PROJECT_OK && holds() == CU_PROJECT_OK);
    save(&song, DocKind::OtherProject);                                     // another project over its file, then it is backed up
    CHECK(file() == CU_PROJECT_UNAVAILABLE && snap() == CU_PROJECT_UNAVAILABLE);
    CHECK(!backupProject(backup, false, inGap) && snap() == CU_PROJECT_OK); // the backup is its own file
    g_cb.file = song;
    save(&song);
    CHECK(snap() == CU_PROJECT_OK && holds() == CU_PROJECT_OK);
    CHECK(!backupProject(backup, false, inGap) && key() == keyA);           // the open project is the backup from now on
    CHECK(holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK);
    CHECK(api->matches(&g_a, &id, utf8(backup).c_str()) == CU_PROJECT_OK);
    g_cb.file = song;                                                       // Save As back
    save(&song);
    CHECK(holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK && holds() == CU_PROJECT_OK);
    save(&other, DocKind::OtherProject);
    CHECK(holds() == CU_PROJECT_OK);
    save(&templ);
    CHECK(holds() == CU_PROJECT_OK);
    save(&song);                                                            // Save
    CHECK(holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK && holds() == CU_PROJECT_OK);
    save(&other, DocKind::Unknown);                                         // a document the core cannot place
    CHECK(holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK);
    save(nullptr, DocKind::OtherProject);                                   // a path it cannot read
    CHECK(holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK);
    for (DocKind kind : { DocKind::OtherProject, DocKind::Copy, DocKind::Unknown }) {   // another document over the active file
        g_cb.docRoot = &g_cb.rootB;
        save(&song, kind);
        CHECK(holds() == CU_PROJECT_UNAVAILABLE && snap() == CU_PROJECT_UNAVAILABLE && file() == CU_PROJECT_UNAVAILABLE);
        save(&song);
        CHECK(holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK && holds() == CU_PROJECT_OK && file() == CU_PROJECT_OK);
    }
    std::thread([&] { save(&autosave); }).join();                           // off the UI thread: not looked at, so it counts
    CHECK(holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK);
    g_cb.duringSave = [&] { g_cb.file = song2; };                           // Save New Version
    save(&song2);
    g_cb.duringSave = nullptr;
    CHECK(holds() == CU_PROJECT_STALE && api->matches(&g_a, &id, path2.c_str()) == CU_PROJECT_STALE);
    CHECK(snap() == CU_PROJECT_OK && id.activation == 1 && api->matches(&g_a, &id, path2.c_str()) == CU_PROJECT_OK);
    g_cb.duringSave = [&] { g_cb.file = song; };                            // Save As back over the first file
    save(&song);
    g_cb.duringSave = nullptr;
    CHECK(api->matches(&g_a, &id, path2.c_str()) == CU_PROJECT_STALE);
    CHECK(key() == keyA && g_cb.listeners.size() == 1);

    // --- Changes without a save ---
    CHECK(snap() == CU_PROJECT_OK);
    g_cb.file = song2;                                                      // a Save As over a file, not written yet; it fails
    CHECK(file() == CU_PROJECT_UNSAVED && holds() == CU_PROJECT_UNSAVED);
    g_cb.file = song;
    CHECK(holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK);
    g_cb.activation += 1;                                                   // active again after a switch, or File > Revert
    CHECK(holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK && id.activation == g_cb.activation);
    CHECK(put(song, "replacement") && holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK);   // a new file ID
    {
        HANDLE h = CreateFileW(song.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        FILETIME t{ 1, 0x01D00000 };
        CHECK(h != INVALID_HANDLE_VALUE && SetFileTime(h, nullptr, nullptr, &t));                        // written in place
        CloseHandle(h);
        CHECK(holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK);
        Sleep(20);                                                          // file times move in steps
        h = CreateFileW(song.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        DWORD done = 0;
        CHECK(h != INVALID_HANDLE_VALUE && WriteFile(h, "x", 1, &done, nullptr) && SetFileTime(h, nullptr, nullptr, &t));   // and the time put back
        CloseHandle(h);
        CHECK(holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK);
    }
    kProjectService.onModDisconnect("first", false);
    CHECK(holds() == CU_PROJECT_STALE && snap() == CU_PROJECT_OK);

    // --- A switch, seen half way ---
    act = 77;
    need = 77;
    g_cb.root = nullptr;                                                    // the first of two CU_EVENT_PROJECT_CHANGED
    CHECK(api->activation(&act) == CU_PROJECT_NO_PROJECT && file() == CU_PROJECT_NO_PROJECT && snap() == CU_PROJECT_NO_PROJECT);
    g_cb.root = &g_cb.rootB;
    g_cb.file = other;
    const uint64_t last = g_cb.activation;
    g_cb.activation = 0;                                                    // Cubase has it, the model has not announced it
    CHECK(api->activation(&act) == CU_PROJECT_BUSY && file() == CU_PROJECT_BUSY && snap() == CU_PROJECT_BUSY);
    CHECK(act == 77 && need == 77);                                         // nothing written on a refusal
    g_cb.activation = last + 1;
    CHECK(api->activation(&act) == CU_PROJECT_OK && act == last + 1 && snap() == CU_PROJECT_OK);

    // --- Never saved, saved and gone, unreadable ---
    g_cb.root = &g_cb.rootA;
    g_cb.file.clear();                                                      // a new project without a folder
    CHECK(file() == CU_PROJECT_UNSAVED && snap() == CU_PROJECT_UNSAVED && api->activation(&act) == CU_PROJECT_OK);
    g_cb.noFile = cb::ProjectPath::Unknown;
    CHECK(file() == CU_PROJECT_UNAVAILABLE && snap() == CU_PROJECT_UNAVAILABLE);
    const std::wstring planned = join(dir, L"new.cpr");
    g_cb.file = planned;                                                    // a new project with a planned file
    CHECK(file() == CU_PROJECT_UNSAVED && snap() == CU_PROJECT_UNSAVED);
    save(&planned);
    CHECK(file() == CU_PROJECT_OK && snap() == CU_PROJECT_OK);
    CHECK(removeFile(planned));                                             // deleted outside
    CHECK(snap() == CU_PROJECT_FILE_GONE && file() == CU_PROJECT_OK);
    save(&other, DocKind::Unknown);                                         // the core looks at the disk again
    CHECK(snap() == CU_PROJECT_FILE_GONE && file() == CU_PROJECT_OK);
    g_cb.root = &g_cb.rootB;                                                // another project with that planned name
    CHECK(file() == CU_PROJECT_UNSAVED);
    g_cb.root = &g_cb.rootA;                                                // back, or a new project at a closed one's address
    CHECK(file() == CU_PROJECT_UNAVAILABLE && snap() == CU_PROJECT_UNAVAILABLE);
    save(&planned);
    CHECK(file() == CU_PROJECT_OK && snap() == CU_PROJECT_OK);

    // --- Two new projects planned under one name, the first one saved ---
    auto refused = [&] {
        return file() == CU_PROJECT_UNAVAILABLE && snap() == CU_PROJECT_UNAVAILABLE &&
               api->matches(&g_a, &id, utf8(planned).c_str()) == CU_PROJECT_UNAVAILABLE;
    };
    auto holdsPlanned = [&] { return api->matches(&g_a, &id, utf8(planned).c_str()) == CU_PROJECT_OK; };
    g_cb.root = &g_cb.rootB;
    CHECK(refused());                                                       // rootA's file, never written by this one
    save(&templ);                                                           // a template is not its file either
    CHECK(refused());
    g_cb.docRoot = &g_cb.rootA;
    save(&planned, DocKind::OtherProject);                                  // the owner, saved in the background
    CHECK(refused());
    g_cb.root = &g_cb.rootA;
    CHECK(file() == CU_PROJECT_OK && snap() == CU_PROJECT_OK);              // the owner, back again
    g_cb.root = &g_cb.rootB;
    CHECK(refused());
    const std::wstring moved = join(dir, L"new-01.cpr");
    g_cb.duringSave = [&] { CHECK(put(moved, "m")); g_cb.file = moved; };   // unstable mode: written somewhere else
    save(&planned);
    g_cb.duringSave = nullptr;
    CHECK(file() == CU_PROJECT_OK && snap() == CU_PROJECT_OK);
    g_cb.file = planned;                                                    // Save As over the other one's file
    save(&planned);
    CHECK(file() == CU_PROJECT_OK && snap() == CU_PROJECT_OK);

    // --- Two open projects, one file: it is the last writer's ---
    CHECK(snap() == CU_PROJECT_OK);
    g_cb.root = &g_cb.rootA;                                                // its file before that Save As
    CHECK(refused());
    save(&planned);
    CHECK(file() == CU_PROJECT_OK && snap() == CU_PROJECT_OK && holdsPlanned());
    g_cb.root = &g_cb.rootB;
    CHECK(refused());
    g_cb.docRoot = &g_cb.rootB;
    g_cb.root = &g_cb.rootA;
    save(&planned, DocKind::OtherProject);                                  // rootB again, not the active one
    CHECK(refused());
    g_cb.root = &g_cb.rootB;
    CHECK(file() == CU_PROJECT_OK && snap() == CU_PROJECT_OK && holdsPlanned());
    // Two new projects, both saved to the name they were planned under.
    const std::wstring twice = join(dir, L"twice.cpr");
    int newA = 0, newB = 0;
    auto open = [&](void* root) { g_cb.root = root; return file(); };
    g_cb.file = twice;
    CHECK(open(&newA) == CU_PROJECT_UNSAVED && open(&newB) == CU_PROJECT_UNSAVED && open(&newA) == CU_PROJECT_UNSAVED);
    save(&twice);
    CHECK(file() == CU_PROJECT_OK && open(&newB) == CU_PROJECT_UNAVAILABLE);
    save(&twice);
    CHECK(file() == CU_PROJECT_OK && snap() == CU_PROJECT_OK);
    CHECK(open(&newA) == CU_PROJECT_UNAVAILABLE && snap() == CU_PROJECT_UNAVAILABLE);
    CHECK(open(&newB) == CU_PROJECT_OK && removeFile(twice));
    g_cb.root = &g_cb.rootB;
    g_cb.file = planned;
    CHECK(file() == CU_PROJECT_OK);

    // --- A closed project's address, used by a new project ---
    CHECK(removeFile(planned));
    g_cb.root = nullptr;
    CHECK(file() == CU_PROJECT_NO_PROJECT);
    projectdata::stored("first");                                           // the ticker's look while nothing is open
    g_cb.root = &g_cb.rootB;
    CHECK(file() == CU_PROJECT_UNAVAILABLE && snap() == CU_PROJECT_UNAVAILABLE);
    g_cb.file.clear();                                                      // one without a path yet, then planned there
    g_cb.noFile = cb::ProjectPath::None;
    CHECK(file() == CU_PROJECT_UNSAVED);
    projectdata::stored("first");
    g_cb.file = planned;
    CHECK(file() == CU_PROJECT_UNSAVED && snap() == CU_PROJECT_UNSAVED);
    g_cb.file.clear();
    projectdata::stored("first");
    CHECK(file() == CU_PROJECT_UNSAVED && put(planned, "another project's"));
    g_cb.file = planned;                                                    // over a file that is there, not written yet
    CHECK(file() == CU_PROJECT_UNAVAILABLE && snap() == CU_PROJECT_UNAVAILABLE);
    // The same at once, without a look at one that has no path.
    save(&planned);
    CHECK(file() == CU_PROJECT_OK && removeFile(planned));
    g_cb.root = nullptr;
    g_cb.closed = &g_cb.rootB;
    projectdata::stored("first");
    g_cb.closed = nullptr;
    g_cb.root = &g_cb.rootB;
    CHECK(file() == CU_PROJECT_UNSAVED && snap() == CU_PROJECT_UNSAVED);

    // --- A Save As that fails: back at its own file ---
    g_cb.file = moved;
    g_cb.root = &g_cb.rootA;
    CHECK(file() == CU_PROJECT_OK);
    g_cb.file = planned;
    CHECK(file() == CU_PROJECT_UNSAVED);
    g_cb.file = moved;
    CHECK(file() == CU_PROJECT_OK && snap() == CU_PROJECT_OK && removeFile(moved));
    g_cb.closed = &g_cb.rootB;
    projectdata::stored("first");
    g_cb.closed = nullptr;
    g_cb.root = &g_cb.rootB;                                                // another one, opened from a file

    // --- The key: one per open project, never another project's ---
    {
        g_cb.closed = nullptr;
        for (void* r : { (void*)&g_cb.rootA, (void*)&g_cb.rootB }) ends(r);     // all closed; two new projects
        CHECK(g_cb.listeners.empty());
        std::set<uint64_t> given{ keyA };
        auto isNew = [&](uint64_t k) { return k > 0 && given.insert(k).second; };
        auto at = [&](void* root, const std::wstring& path) { g_cb.root = root; g_cb.file = path; ++g_cb.activation; return key(); };
        g_cb.noFile = cb::ProjectPath::None;
        const uint64_t a = at(&g_cb.rootA, L"");                                // never saved
        const uint64_t b = at(&g_cb.rootB, L"");                                // another one, just like it
        CHECK(isNew(a) && isNew(b));
        CHECK(at(&g_cb.rootA, L"") == a && at(&g_cb.rootB, L"") == b);          // switched away and back
        g_cb.noFile = cb::ProjectPath::Unknown;                                 // whatever the path answers
        CHECK(file() == CU_PROJECT_UNAVAILABLE && key() == b);
        g_cb.noFile = cb::ProjectPath::None;
        at(&g_cb.rootA, L"");
        const std::wstring first = join(dir, L"first.cpr"), later = join(dir, L"first-01.cpr"), renamed = join(dir, L"renamed.cpr");
        g_cb.file = first;
        save(&first);                                                           // the first save, then Save New Version
        CHECK(file() == CU_PROJECT_OK && key() == a);
        g_cb.file = later;
        save(&later);
        CHECK(key() == a && at(&g_cb.rootB, L"") == b && at(&g_cb.rootA, later) == a);
        CHECK(MoveFileW(later.c_str(), renamed.c_str()) && key() == a);         // outside Cubase
        CHECK(at(&g_cb.rootB, L"") == b && at(&g_cb.rootA, later) == a);

        // Closed, and another one at its address before anything looked: the same activation and file in the worst case.
        g_cb.cancelled.clear();
        ends(&g_cb.rootA);
        CHECK(g_cb.cancelled == decltype(g_cb.cancelled)(1, { &g_cb.rootA, 0 }));   // its queue goes, after the listener
        const uint64_t a2 = key();
        CHECK(isNew(a2) && key() == a2);
        CHECK(at(&g_cb.rootB, L"") == b);                                       // the other open one is not touched
        // The same while another project is active, and twice before the next look.
        ends(&g_cb.rootA);
        ends(&g_cb.rootA);
        CHECK(key() == b && isNew(at(&g_cb.rootA, first)));
        // Reopened from the same file, as File > Revert does: a new project.
        int again = 0;
        CHECK(isNew(at(&again, first)));
        ends(&again);
        // Told on another thread; told only that it is about to end.
        at(&g_cb.rootA, first);
        std::thread([] { ends(&g_cb.rootA); }).join();
        CHECK(isNew(key()));
        g_cb.cancelled.clear();
        ends(&g_cb.rootA, Steinberg::IDependent::kWillDestroy);
        CHECK(g_cb.cancelled.empty() && g_cb.listeners.count(&g_cb.rootA) == 1);    // it may live on: only its key is over
        CHECK(isNew(key()) && g_cb.listeners.count(&g_cb.rootA) == 1);              // the old listener made way
        const uint64_t last = key();
        ends(&g_cb.rootA, Steinberg::IDependent::kChanged);                     // any other message is not an end
        CHECK(key() == last);
        // Asked while it is closing, after its end was told: no number, so none that the next one could get.
        ends(&g_cb.rootA);
        g_cb.closed = &g_cb.rootA;
        uint64_t k = 77;
        CHECK(api->key(&k) == CU_PROJECT_UNAVAILABLE && k == 77);
        g_cb.closed = nullptr;
        CHECK(isNew(key()));

        // No answer: nothing written, as the other functions.
        CHECK(api->key(nullptr) == CU_PROJECT_BAD_ARG);
        int rc = 0;
        std::thread([&] { rc = api->key(&k); }).join();
        CHECK(rc == CU_PROJECT_THREAD);
        const uint64_t number = std::exchange(g_cb.activation, 0);              // the switch is still to be announced
        CHECK(api->key(&k) == CU_PROJECT_BUSY);
        g_cb.activation = number;
        void* root = std::exchange(g_cb.root, nullptr);
        CHECK(api->key(&k) == CU_PROJECT_NO_PROJECT);
        g_cb.root = root;
        // Cubase would not tell the project's end: no key, the rest answers.
        g_cb.detachable = false;
        CHECK(api->key(&k) == CU_PROJECT_UNAVAILABLE && api->activation(&act) == CU_PROJECT_OK);
        g_cb.detachable = true;
        ends(&g_cb.rootA);
        g_cb.listens = false;
        CHECK(api->key(&k) == CU_PROJECT_UNAVAILABLE && k == 77 && api->activation(&act) == CU_PROJECT_OK);
        g_cb.listens = true;
        ends(&g_cb.rootA);                                                      // nobody hears it: a later project there
        CHECK(api->key(&k) == CU_PROJECT_UNAVAILABLE && k == 77 && !g_cb.listeners.count(&g_cb.rootA));
        for (const std::wstring& f : { first, renamed }) CHECK(removeFile(f));
        ends(&g_cb.rootB);
        g_cb.root = &g_cb.rootB;
        CHECK(isNew(key()));
    }

    // --- The name: Cubase's own, whatever the file is ---
    {
        const std::string saved = utf8(g_cb.title);
        char text[32];
        auto name = [&] { return api->name(text, sizeof text, &need); };
        std::fill(std::begin(text), std::end(text), '!');
        CHECK(api->name(nullptr, 1, &need) == CU_PROJECT_BAD_ARG && api->name(nullptr, 0, nullptr) == CU_PROJECT_BAD_ARG);
        CHECK(api->name(nullptr, 0, &need) == CU_PROJECT_SHORT && need == saved.size() + 1);
        CHECK(api->name(text, need - 1, &need) == CU_PROJECT_SHORT && text[0] == '!' && need == saved.size() + 1);
        CHECK(api->name(text, need, &need) == CU_PROJECT_OK && saved == text && text[need] == '!');
        g_cb.file.clear();
        g_cb.title = L"Untitled1";
        for (auto why : { cb::ProjectPath::None, cb::ProjectPath::Unknown }) {      // never saved; the path cannot be read
            g_cb.noFile = why;
            CHECK(file() != CU_PROJECT_OK && name() == CU_PROJECT_OK && !std::strcmp(text, "Untitled1"));
        }
        g_cb.file = song;
        inside = 0;
        g_cb.duringSave = [&] { inside = name(); };
        save(&autosave);
        g_cb.duringSave = nullptr;
        CHECK(inside == CU_PROJECT_BUSY);
        need = 77;
        strcpy_s(text, "kept");
        const wchar_t half[] = { 0xD800, 0 };
        for (const wchar_t* bad : { L"", half }) {                              // not readable; no UTF-8 form
            g_cb.title = bad;
            CHECK(name() == CU_PROJECT_UNAVAILABLE && key() > 0);
        }
        g_cb.title = L"Untitled1";
        const uint64_t number = std::exchange(g_cb.activation, 0);
        CHECK(name() == CU_PROJECT_BUSY);
        g_cb.activation = number;
        void* root = std::exchange(g_cb.root, nullptr);
        CHECK(name() == CU_PROJECT_NO_PROJECT);
        g_cb.root = root;
        int rc = 0;
        std::thread([&] { rc = name(); }).join();
        CHECK(rc == CU_PROJECT_THREAD && need == 77 && !std::strcmp(text, "kept"));
        CHECK(name() == CU_PROJECT_OK);
    }

    // --- Reads off, then Cubays stopping ---
    g_cb.file = other;
    CHECK(snap() == CU_PROJECT_OK);
    g_cb.reads = false;
    CHECK(api->matches(&g_a, &id, utf8(other).c_str()) == CU_PROJECT_UNAVAILABLE && api->activation(&act) == CU_PROJECT_UNAVAILABLE);
    CHECK(!key() && api->name(nullptr, 0, &need) == CU_PROJECT_UNAVAILABLE);
    g_cb.reads = true;
    CHECK(api->matches(&g_a, &id, utf8(other).c_str()) == CU_PROJECT_STALE);
    int ending = 0;
    void* active = std::exchange(g_cb.root, &ending);
    CHECK(key() > 0);
    ends(&ending, Steinberg::IDependent::kWillDestroy);
    g_cb.root = active;
    CHECK(key() > 0 && g_cb.listeners.size() == 2);
    g_cb.alive.clear();
    kProjectService.onBeforeStopMods();
    CHECK(g_cb.alive == std::vector<void*>{ active });                      // only the project known to be alive is touched
    CHECK(snap() == CU_PROJECT_UNAVAILABLE && file() == CU_PROJECT_UNAVAILABLE && api->activation(&act) == CU_PROJECT_UNAVAILABLE);
    CHECK(!key() && g_cb.listeners.empty() && api->name(nullptr, 0, &need) == CU_PROJECT_UNAVAILABLE);

    for (const std::wstring& f : { song, song2, other, autosave, backup, templ }) CHECK(removeFile(f));
    RemoveDirectoryW(parentOf(backup).c_str());
    RemoveDirectoryW(parentOf(templ).c_str());
    CHECK(RemoveDirectoryW(dir.c_str()));                                   // nothing else was written
    std::printf("project service selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
