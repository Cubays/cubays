// Offline selftest of a mod's settings file (settingsfile.cpp, settings\<id>.json): reading, writing and the Restore defaults
// removal of the declared keys. No Cubase. Exit code 0 = all passed.
#include <windows.h>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include "replacefile.h"
#include "settingsfile.h"

using namespace cucu;
using settingsfile::Load;
using settingsfile::Restore;
using Map = std::map<std::string, std::string>;
using Keys = std::set<std::string>;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void put(const std::wstring& p, const std::string& text)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << text;
}

static std::string get(const std::wstring& p)
{
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

static double nowMs()
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return 1000.0 * (double)c.QuadPart / (double)f.QuadPart;
}

// Another program's look at the file: open without delete share, so it cannot be swapped out.
static HANDLE hold(const std::wstring& p)
{
    return CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

static DWORD WINAPI letGoSoon(void* h)
{
    Sleep(20);
    CloseHandle(static_cast<HANDLE>(h));
    return 0;
}

int main()
{
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"cubays-settingsfile-selftest-" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring file = dir + L"\\mod.json";
    DeleteFileW(file.c_str());
    Map m;

    // load: no file, an empty or blank file, an object, what is not an object, a file that cannot be opened
    CHECK(settingsfile::load(file, m) == Load::Missing && m.empty());
    put(file, "");
    CHECK(settingsfile::load(file, m) == Load::Ok && m.empty());
    put(file, " \r\n\t");
    CHECK(settingsfile::load(file, m) == Load::Ok && m.empty());
    put(file, "{ \"a\": \"x\", \"b\": true, \"c\": 4, \"d\": [1], \"e\": {\"f\": 1}, \"g\": null }");
    CHECK(settingsfile::load(file, m) == Load::Ok && m.size() == 3 && m["a"] == "x" && m["b"] == "true" && m["c"] == "4");   // arrays, objects, null are not settings
    put(file, "[\"a\"]");
    CHECK(settingsfile::load(file, m) == Load::NotObject && m.empty());
    put(file, "{ \"a\": \"x\", ");
    CHECK(settingsfile::load(file, m) == Load::NotObject);
    DeleteFileW(file.c_str());
    CreateDirectoryW(file.c_str(), nullptr);
    CHECK(settingsfile::load(file, m) == Load::Unopenable);
    RemoveDirectoryW(file.c_str());
    CHECK(settingsfile::usable(Load::Ok) && settingsfile::usable(Load::Missing) && !settingsfile::usable(Load::Unopenable) && !settingsfile::usable(Load::NotObject));

    // save: a round trip with text that needs escaping, no leftover temp file, an empty map is an empty object
    {
        Map w{ { "plain", "1" }, { "quote", "a \"b\" \\ c" }, { "line", "x\ny\tz" }, { "uni", "\xE5\x9B\xBE" }, { "ctl", std::string("a\x01" "b") } };
        CHECK(settingsfile::save(file, w) && !exists(file + L".tmp"));
        CHECK(settingsfile::load(file, m) == Load::Ok && m == w);
        CHECK(settingsfile::save(file, Map{}) && settingsfile::load(file, m) == Load::Ok && m.empty() && get(file).find('"') == std::string::npos);
        DeleteFileW(file.c_str());
        CreateDirectoryW(file.c_str(), nullptr);
        CHECK(!settingsfile::save(file, w) && exists(file) && !exists(file + L".tmp"));       // cannot replace: false, nothing left behind
        RemoveDirectoryW(file.c_str());
    }

    // Restore defaults: the declared keys go, every other key stays
    {
        const Keys declared{ "startFolded", "defaultView", "cardWidth" };
        Map w{ { "startFolded", "false" }, { "defaultView", "list" }, { "splitW", "312.5" }, { "lastChoice", "b" }, { "unrelated", "keep" } };
        CHECK(settingsfile::save(file, w));
        std::vector<std::string> removed;
        CHECK(settingsfile::removeKeys(file, declared, &removed) == Restore::Restored);
        CHECK(removed.size() == 2 && removed[0] == "defaultView" && removed[1] == "startFolded");     // cardWidth was not stored: not listed
        CHECK(settingsfile::load(file, m) == Load::Ok && m.size() == 3 && m["splitW"] == "312.5" && m["lastChoice"] == "b" && m["unrelated"] == "keep");
        CHECK(!exists(file + L".tmp"));

        // again: nothing stored for them, the file is not rewritten (same bytes, same stamp)
        const std::string before = get(file);
        WIN32_FILE_ATTRIBUTE_DATA a{}, b{};
        GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &a);
        Sleep(30);
        CHECK(settingsfile::removeKeys(file, declared, &removed) == Restore::Nothing && removed.empty());
        GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &b);
        CHECK(get(file) == before && CompareFileTime(&a.ftLastWriteTime, &b.ftLastWriteTime) == 0);

        // a key that only a declared one resembles is not touched (exact names, case counts)
        CHECK(settingsfile::save(file, Map{ { "startfolded", "x" }, { "startFolded2", "y" }, { "startFolded", "z" } }));
        CHECK(settingsfile::removeKeys(file, declared) == Restore::Restored && settingsfile::load(file, m) == Load::Ok &&
              m.size() == 2 && m.count("startfolded") && m.count("startFolded2") && !m.count("startFolded"));

        // everything declared: an empty object stays (the file is the mod's, it exists)
        CHECK(settingsfile::save(file, Map{ { "startFolded", "true" } }));
        CHECK(settingsfile::removeKeys(file, declared) == Restore::Restored && exists(file) && settingsfile::load(file, m) == Load::Ok && m.empty());

        // nothing declared: nothing to remove
        CHECK(settingsfile::save(file, w));
        CHECK(settingsfile::removeKeys(file, Keys{}, &removed) == Restore::Nothing && removed.empty() && settingsfile::load(file, m) == Load::Ok && m == w);

        // a number the file holds is read as text and written back as the text the mods read
        put(file, "{ \"startFolded\": true, \"splitW\": 312.5 }");
        CHECK(settingsfile::removeKeys(file, declared) == Restore::Restored && settingsfile::load(file, m) == Load::Ok && m.size() == 1 && m["splitW"] == "312.5");
    }

    // no file: nothing to restore, and none is made
    DeleteFileW(file.c_str());
    CHECK(settingsfile::removeKeys(file, Keys{ "a" }) == Restore::Nothing && !exists(file));
    put(file, "");
    CHECK(settingsfile::removeKeys(file, Keys{ "a" }) == Restore::Nothing && get(file).empty());

    // a file that cannot be read as an object is never written over
    put(file, "{ \"a\": \"1\", ");
    CHECK(settingsfile::removeKeys(file, Keys{ "a" }) == Restore::Unreadable && get(file) == "{ \"a\": \"1\", ");
    put(file, "[\"a\"]");
    CHECK(settingsfile::removeKeys(file, Keys{ "a" }) == Restore::Unreadable && get(file) == "[\"a\"]");
    DeleteFileW(file.c_str());
    CreateDirectoryW(file.c_str(), nullptr);
    CHECK(settingsfile::removeKeys(file, Keys{ "a" }) == Restore::Unreadable && exists(file));
    RemoveDirectoryW(file.c_str());

    // held open for a moment: the save waits for it and succeeds
    {
        CHECK(settingsfile::save(file, Map{ { "a", "1" } }));
        HANDLE h = hold(file);
        CHECK(h != INVALID_HANDLE_VALUE);
        HANDLE th = CreateThread(nullptr, 0, &letGoSoon, h, 0, nullptr);
        CHECK(th != nullptr);
        CHECK(settingsfile::save(file, Map{ { "a", "2" } }) && !exists(file + L".tmp"));
        WaitForSingleObject(th, INFINITE);
        CloseHandle(th);
        CHECK(settingsfile::load(file, m) == Load::Ok && m["a"] == "2");
    }

    // saves that follow each other at once: none fails on a short refusal. On a loaded machine one can outlast the whole wait
    // (replacefile.h); it fails only then, never at once.
    {
        int lost = 0, atOnce = 0, last = -1;
        double slowest = 0;
        for (int i = 0; i < 500; ++i) {
            const double t = nowMs();
            const bool ok = settingsfile::save(file, Map{ { "n", std::to_string(i) } });
            const double d = nowMs() - t;
            if (d > slowest) slowest = d;
            if (ok) last = i;
            else {
                ++lost;
                atOnce += d < kReplaceRetryMs - 20;
                std::printf("save %d refused for %.0f ms\n", i, d);
            }
        }
        std::printf("500 saves in a row: %d failed, the slowest took %.0f ms\n", lost, slowest);
        CHECK(atOnce == 0 && lost < 250 && !exists(file + L".tmp"));       // wide: a long stall takes dozens in a row
        CHECK(settingsfile::load(file, m) == Load::Ok && m["n"] == std::to_string(last));
    }

    // permanent failures: false, the file unchanged, no temp file, the wait bounded
    {
        put(file, "{ \"a\": \"1\" }");
        HANDLE h = hold(file);
        CHECK(h != INVALID_HANDLE_VALUE);
        double t = nowMs();
        CHECK(!settingsfile::save(file, Map{ { "a", "2" } }));
        t = nowMs() - t;
        CloseHandle(h);
        std::printf("held for good: gave up after %.0f ms\n", t);
        CHECK(t >= kReplaceRetryMs - 20 && t < 3000);              // it did keep trying (20: the tick count's step), and stopped
        CHECK(get(file) == "{ \"a\": \"1\" }" && !exists(file + L".tmp"));

        // read-only: no point in waiting (the quickest of five, so that a busy machine does not count)
        SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_READONLY);
        double best = 1e9;
        for (int i = 0; i < 5; ++i) {
            double t0 = nowMs();
            CHECK(!settingsfile::save(file, Map{ { "a", "2" } }));
            const double d = nowMs() - t0;
            if (d < best) best = d;
        }
        SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_NORMAL);
        std::printf("read-only: gave up after %.1f ms\n", best);
        CHECK(best < kReplaceRetryMs / 2);
        CHECK(get(file) == "{ \"a\": \"1\" }" && !exists(file + L".tmp"));

        const std::wstring none = dir + L"\\none\\mod.json";          // missing folder
        CHECK(!settingsfile::save(none, Map{ { "a", "2" } }) && !exists(none) && !exists(none + L".tmp"));
    }

    // the file replaced by something that cannot be swapped out: WriteFailed, unchanged
    {
        put(file, "{ \"a\": \"1\" }");
        HANDLE h = hold(file);                                     // held open: no delete / rename share
        CHECK(h != INVALID_HANDLE_VALUE);
        CHECK(settingsfile::removeKeys(file, Keys{ "a" }) == Restore::WriteFailed && !exists(file + L".tmp"));
        CloseHandle(h);
        CHECK(get(file) == "{ \"a\": \"1\" }");
    }

    DeleteFileW(file.c_str());
    DeleteFileW((file + L".tmp").c_str());
    RemoveDirectoryW(dir.c_str());
    std::printf("settingsfile selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail == 0 ? 0 : 1;
}
