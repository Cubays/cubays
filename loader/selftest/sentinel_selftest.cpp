// Offline selftest of sentinel_logic.h: the crash sentinel's record while another handle holds session.dat, leftovers of
// processes that are gone, a second session that is still running. Works in a folder of its own under %TEMP%.
// No Cubase. Exit code 0 = all passed.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>
#include "sentinel_logic.h"

using namespace cucu::sentinel;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static std::wstring g_dir;
static std::set<DWORD> g_alive;
static bool alive(DWORD pid, ULONGLONG) { return g_alive.count(pid) != 0; }

static std::wstring at(const wchar_t* name) { return g_dir + L"\\" + name; }
static bool exists(const wchar_t* name) { return GetFileAttributesW(at(name).c_str()) != INVALID_FILE_ATTRIBUTES; }

static Sentinel sample(DWORD pid, ULONGLONG started)
{
    Sentinel s{};
    memcpy(s.magic, kMagic, sizeof kMagic);
    s.pid = pid;
    s.started = started;
    return s;
}

static void put(const wchar_t* name, const void* data, DWORD size)
{
    HANDLE f = CreateFileW(at(name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD done = 0;
    CHECK(f != INVALID_HANDLE_VALUE && WriteFile(f, data, size, &done, nullptr) && done == size);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
}
static void put(const wchar_t* name, DWORD pid, ULONGLONG started)
{
    Sentinel s = sample(pid, started);
    put(name, &s, sizeof s);
}

// A session as safestart.cpp holds its record: the file and its mapping stay open until the process ends.
struct Session {
    std::wstring path;
    HANDLE file = INVALID_HANDLE_VALUE, map = nullptr;
    Sentinel* view = nullptr;

    bool start(DWORD pid, ULONGLONG started)
    {
        file = create(g_dir, pid, path);
        if (file == INVALID_HANDLE_VALUE) return false;
        map = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, sizeof(Sentinel), nullptr);
        view = map ? static_cast<Sentinel*>(MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, sizeof(Sentinel))) : nullptr;
        if (view) *view = sample(pid, started);
        return view != nullptr;
    }
    void end()                               // the process goes and leaves the file
    {
        if (view) UnmapViewOfFile(view);
        if (map) CloseHandle(map);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        view = nullptr;
        map = nullptr;
        file = INVALID_HANDLE_VALUE;
    }
    std::wstring name() const { return fileName(path); }
    ~Session() { end(); }
};

static void clear()
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g_dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW(at(fd.cFileName).c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    g_alive.clear();
}

int main()
{
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    g_dir = tmp + (L"cubays-sentinel-selftest-" + std::to_wstring(GetCurrentProcessId()));
    CreateDirectoryW(g_dir.c_str(), nullptr);
    clear();

    // 1. nothing in the way: the record is session.dat, and the next start reads it back
    {
        CHECK(readAll(g_dir).empty());
        Session a;
        CHECK(a.start(100, 10));
        CHECK(a.name() == L"session.dat");
        a.end();
        std::vector<Record> g = gone(readAll(g_dir), alive);
        CHECK(g.size() == 1 && g[0].valid && g[0].s.pid == 100 && g[0].s.started == 10);
    }

    // 2. an older Cubase still runs and holds session.dat: the new session records beside it, and the start after finds
    //    that record and judges it, the older one stays as it is
    clear();
    {
        Session old, next;
        CHECK(old.start(100, 10));
        g_alive = { 100 };
        CHECK(gone(readAll(g_dir), alive).empty());
        CHECK(next.start(200, 20));
        CHECK(next.name() == L"session.200.dat");
        CHECK(old.view && old.view->pid == 100);
        if (next.view) strcpy_s(next.view->owner, "some-mod");
        next.end();                                                     // crashed or killed: the file stays
        std::vector<Record> g = gone(readAll(g_dir), alive);
        CHECK(g.size() == 1 && g[0].s.pid == 200 && !strcmp(g[0].s.owner, "some-mod"));
        for (const Record& r : g) remove(r);
        CHECK(!exists(L"session.200.dat"));
        CHECK(exists(L"session.dat") && old.view && old.view->pid == 100);

        DeleteFileW(next.path.c_str());                                 // a clean end leaves nothing to judge
        CHECK(next.start(300, 30));
        DeleteFileW(next.path.c_str());
        next.end();
        CHECK(gone(readAll(g_dir), alive).empty());
    }

    // 3. a hung Cubase that counts as gone but still holds and maps its file: judged, then removed for good
    clear();
    {
        Session hung, next;
        CHECK(hung.start(100, 10));
        std::vector<Record> g = gone(readAll(g_dir), alive);
        CHECK(g.size() == 1 && g[0].s.pid == 100);
        for (const Record& r : g) remove(r);
        CHECK(readAll(g_dir).empty());
        CHECK(next.start(200, 20));
        CHECK(next.name() == L"session.dat");
    }

    // 4. session.dat held by a handle that shares nothing: not readable, not touched, the record goes beside it
    clear();
    {
        put(L"session.dat", 100, 10);
        HANDLE held = CreateFileW(at(L"session.dat").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(held != INVALID_HANDLE_VALUE);
        CHECK(readAll(g_dir).empty());
        Session next;
        CHECK(next.start(200, 20));
        CHECK(next.name() == L"session.200.dat");
        next.end();
        std::vector<Record> g = gone(readAll(g_dir), alive);
        CHECK(g.size() == 1 && g[0].s.pid == 200);
        CloseHandle(held);
        CHECK(gone(readAll(g_dir), alive).size() == 2);
    }

    // 5. leftovers: the newest is the last session, a torn one ranks last, all go; other files stay
    clear();
    {
        const wchar_t* others[] = { L"session.backup.dat", L"session.12a.dat", L"session..dat", L"session.dat.bak",
                                    L"sessions.dat", L"mods.json" };
        for (const wchar_t* name : others) put(name, 900, 900);
        Sentinel torn = sample(500, 99);
        torn.magic[0] = 0;
        put(L"session.500.dat", &torn, sizeof torn);
        put(L"session.dat", 100, 10);
        put(L"session.300.dat", 300, 30);
        put(L"session.400.dat", 400, 20);
        std::vector<Record> g = gone(readAll(g_dir), alive);
        CHECK(g.size() == 4);
        CHECK(g.size() == 4 && g[0].s.pid == 300 && g[1].s.pid == 400 && g[2].s.pid == 100 && !g[3].valid);
        for (const Record& r : g) remove(r);
        CHECK(readAll(g_dir).empty());
        for (const wchar_t* name : others) CHECK(exists(name));
    }

    // 6. two sessions running side by side: neither is judged, a third one leaves both alone
    clear();
    {
        Session a, b, c;
        CHECK(a.start(100, 10));
        g_alive = { 100 };
        CHECK(b.start(200, 20));
        g_alive = { 100, 200 };
        CHECK(gone(readAll(g_dir), alive).empty());
        CHECK(c.start(300, 30));
        CHECK(c.name() == L"session.300.dat");
        CHECK(a.view && a.view->pid == 100 && b.view && b.view->pid == 200);
        c.end();
        g_alive = { 100 };                                              // the second one dies: only it is judged
        std::vector<Record> g = gone(readAll(g_dir), alive);
        CHECK(g.size() == 2 && g[0].s.pid == 300 && g[1].s.pid == 200);
    }

    // 7. another session wrote its record under the name while the guard prompt was open: it is not removed
    clear();
    {
        put(L"session.dat", 100, 10);
        std::vector<Record> g = gone(readAll(g_dir), alive);
        CHECK(g.size() == 1);
        Session other;
        CHECK(other.start(200, 20));
        for (const Record& r : g) remove(r);
        CHECK(exists(L"session.dat"));
        std::vector<Record> now = readAll(g_dir);
        CHECK(now.size() == 1 && now[0].s.pid == 200);
    }

    clear();
    RemoveDirectoryW(g_dir.c_str());
    std::printf("sentinel selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
