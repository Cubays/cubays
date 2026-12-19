// Offline selftest of a mod's settings file (settingsfile.cpp, settings\<id>.json): reading, writing and the Restore defaults
// removal of the declared keys. No Cubase. Exit code 0 = all passed.
#include <windows.h>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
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

    // the file replaced by something that cannot be swapped out: WriteFailed, unchanged
    {
        put(file, "{ \"a\": \"1\" }");
        HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);   // held open: no delete / rename share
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
