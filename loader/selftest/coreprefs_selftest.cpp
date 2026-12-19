// Offline selftest of the core's own settings file (coreprefs.cpp, cubays.json): default, round trip, bad values,
// a corrupt file kept aside, unknown keys kept. No Cubase. Exit code 0 = all passed.
#include <windows.h>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <cubays/cubays.h>
#include "coreprefs.h"
#include "json.h"
#include "log.h"

using namespace cucu;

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
    std::wstring dir = std::wstring(tmp) + L"cubays-coreprefs-selftest-" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(dir.c_str(), nullptr);
    setDataDir(dir);                                  // modsTabZone / setModsTabZone use <dir>\cubays.json
    const std::wstring file = dir + L"\\cubays.json";
    DeleteFileW(file.c_str());
    DeleteFileW((file + L".corrupt").c_str());

    // default: no file
    CHECK(coreprefs::modsTabZone() == CU_ZONE_LOWER);
    CHECK(!exists(file));                             // reading never creates it

    // round trip
    CHECK(coreprefs::setModsTabZone(0));
    CHECK(coreprefs::modsTabZone() == 0);
    CHECK(exists(file) && !exists(file + L".tmp"));
    CHECK(coreprefs::setModsTabZone(CU_ZONE_RIGHT));
    CHECK(coreprefs::modsTabZone() == CU_ZONE_RIGHT);
    CHECK(coreprefs::setModsTabZone(CU_ZONE_LOWER));
    CHECK(coreprefs::modsTabZone() == CU_ZONE_LOWER);
    CHECK(!coreprefs::setModsTabZone(CU_ZONE_LEFT));  // not a place for the Mods tab: refused, file unchanged
    CHECK(!coreprefs::setModsTabZone(CU_ZONE_LOWER | CU_ZONE_RIGHT));
    CHECK(coreprefs::modsTabZone() == CU_ZONE_LOWER);
    {
        json::Value v;
        std::string err;
        CHECK(json::parse(get(file), v, err) && v["modsTab"].str() == "lower");
    }

    // bad values read as the default
    put(file, "{ \"modsTab\": \"sideways\" }");
    CHECK(coreprefs::modsTabZone() == CU_ZONE_LOWER);
    put(file, "{ \"modsTab\": 3 }");
    CHECK(coreprefs::modsTabZone() == CU_ZONE_LOWER);
    put(file, "{ \"modsTab\": \"Hidden\" }");        // values are lower case, as written
    CHECK(coreprefs::modsTabZone() == CU_ZONE_LOWER);
    put(file, "[\"hidden\"]");                        // JSON, but not an object: kept aside like any corrupt file
    CHECK(coreprefs::modsTabZone() == CU_ZONE_LOWER);
    CHECK(!exists(file) && exists(file + L".corrupt"));
    DeleteFileW((file + L".corrupt").c_str());

    // a corrupt file is moved aside and counts as the default; a write after that starts a fresh file
    put(file, "{ \"modsTab\": \"hidden\", ");
    CHECK(coreprefs::modsTabZone() == CU_ZONE_LOWER);
    CHECK(!exists(file));
    CHECK(get(file + L".corrupt") == "{ \"modsTab\": \"hidden\", ");
    CHECK(coreprefs::setModsTabZone(0));
    CHECK(coreprefs::modsTabZone() == 0);
    // corrupt again, found by the write itself: set aside, the new value written
    put(file, "not json");
    CHECK(coreprefs::setModsTabZone(0));
    CHECK(get(file + L".corrupt") == "not json");
    CHECK(coreprefs::modsTabZone() == 0);

    // unknown keys are kept, with their values
    put(file, "{ \"later\": { \"a\": [1, true, null, \"x\\\"y\"] }, \"n\": 2.5, \"modsTab\": \"hidden\" }");
    CHECK(coreprefs::modsTabZone() == 0);
    CHECK(coreprefs::setModsTabZone(CU_ZONE_LOWER));
    {
        json::Value v;
        std::string err;
        CHECK(json::parse(get(file), v, err));
        CHECK(v["modsTab"].str() == "lower");
        CHECK(v["n"].num() == 2.5);
        const json::Value& a = v["later"]["a"];
        CHECK(a.size() == 4 && a[0].num() == 1 && a[1].boolean() && a[2].isNull() && a[3].str() == "x\"y");
    }

    // the update settings: defaults without a file, round trips, bad values read as the default, the keys live side by side
    using update::Mode; using update::AutoTarget; using update::Frequency;
    DeleteFileW(file.c_str());
    CHECK(coreprefs::updateMode() == Mode::Notify && coreprefs::updateTarget() == AutoTarget::Latest);   // no file
    CHECK(coreprefs::updateFrequency() == Frequency::Daily && coreprefs::downloadMirrors().empty());
    CHECK(!exists(file));
    CHECK(coreprefs::setUpdateMode(Mode::Off));
    CHECK(coreprefs::updateMode() == Mode::Off);
    CHECK(coreprefs::modsTabZone() == CU_ZONE_LOWER);
    CHECK(coreprefs::setModsTabZone(0));              // writing the Mods tab keeps the update keys, and the other way round
    CHECK(coreprefs::updateMode() == Mode::Off && coreprefs::modsTabZone() == 0);
    CHECK(coreprefs::setUpdateMode(Mode::Install) && coreprefs::setUpdateTarget(AutoTarget::FixesOnly));
    CHECK(coreprefs::setUpdateFrequency(Frequency::Weekly) && coreprefs::setDownloadMirrors("https://m.example/\nhttps://n.example/"));
    CHECK(coreprefs::updateMode() == Mode::Install && coreprefs::updateTarget() == AutoTarget::FixesOnly);
    CHECK(coreprefs::updateFrequency() == Frequency::Weekly && coreprefs::modsTabZone() == 0);
    CHECK(coreprefs::downloadMirrors() == "https://m.example/\nhttps://n.example/");     // as stored; update::parseMirrors reads it
    {
        json::Value v;
        std::string err;
        CHECK(json::parse(get(file), v, err) && v["updateMode"].str() == "install" && v["updateTarget"].str() == "fixes");
        CHECK(v["updateFrequency"].str() == "weekly" && v["downloadMirrors"].kind == json::Value::Str);
    }
    CHECK(coreprefs::setUpdateFrequency(Frequency::EveryStart) && coreprefs::updateFrequency() == Frequency::EveryStart);
    CHECK(coreprefs::setUpdateFrequency(Frequency::Daily) && coreprefs::setUpdateTarget(AutoTarget::Latest) && coreprefs::setUpdateMode(Mode::Notify));
    put(file, "{ \"updateMode\": \"sometimes\", \"updateTarget\": 3, \"updateFrequency\": \"hourly\", \"downloadMirrors\": 5 }");
    CHECK(coreprefs::updateMode() == Mode::Notify && coreprefs::updateTarget() == AutoTarget::Latest);   // unknown or not text: the default
    CHECK(coreprefs::updateFrequency() == Frequency::Daily && coreprefs::downloadMirrors().empty());
    put(file, "{ \"updateCheck\": false, \"later\": 1 }");   // a file of an earlier 1.0.0 build
    CHECK(coreprefs::updateMode() == Mode::Off);
    put(file, "{ \"updateCheck\": true }");
    CHECK(coreprefs::updateMode() == Mode::Notify);
    put(file, "{ \"updateCheck\": \"no\" }");                // not a bool: the default
    CHECK(coreprefs::updateMode() == Mode::Notify);
    put(file, "{ \"updateCheck\": false, \"updateMode\": \"install\" }");   // the new key wins
    CHECK(coreprefs::updateMode() == Mode::Install);
    put(file, "{ \"updateCheck\": false, \"later\": 1 }");
    CHECK(coreprefs::setUpdateMode(Mode::Notify));
    {
        json::Value v;
        std::string err;
        CHECK(json::parse(get(file), v, err) && v["later"].num() == 1 && v["updateMode"].str() == "notify");
    }
    {
        std::string big(coreprefs::kMirrorsTextMax + 500, 'a');       // an over-long text is cut, not refused
        CHECK(coreprefs::setDownloadMirrors(big) && coreprefs::downloadMirrors().size() == coreprefs::kMirrorsTextMax);
        CHECK(coreprefs::setDownloadMirrors("") && coreprefs::downloadMirrors().empty());
    }
    put(file, "{ \"updateMode\": \"off\", ");        // corrupt: aside, the default
    CHECK(coreprefs::updateMode() == Mode::Notify);
    CHECK(!exists(file) && exists(file + L".corrupt"));
    DeleteFileW((file + L".corrupt").c_str());
    CHECK(coreprefs::readUpdateMode(dir + L"\\none.json") == Mode::Notify);
    CHECK(coreprefs::writeUpdateMode(dir + L"\\none.json", Mode::Off) && coreprefs::readUpdateMode(dir + L"\\none.json") == Mode::Off);
    DeleteFileW((dir + L"\\none.json").c_str());

    // a mod's own Auto update switch: on unless listed; kept next to the other keys
    DeleteFileW(file.c_str());
    CHECK(coreprefs::modAutoUpdate("terminal") && !exists(file));                 // default: on, and reading creates nothing
    CHECK(coreprefs::setModAutoUpdate("terminal", false));
    CHECK(!coreprefs::modAutoUpdate("terminal") && coreprefs::modAutoUpdate("cuantify"));
    CHECK(coreprefs::setModAutoUpdate("cuantify", false) && !coreprefs::modAutoUpdate("terminal") && !coreprefs::modAutoUpdate("cuantify"));
    CHECK(coreprefs::setModAutoUpdate("terminal", false));                        // again: listed once
    {
        json::Value v;
        std::string err;
        CHECK(json::parse(get(file), v, err) && v["autoUpdateOff"].size() == 2);
    }
    CHECK(coreprefs::setModAutoUpdate("terminal", true) && coreprefs::modAutoUpdate("terminal") && !coreprefs::modAutoUpdate("cuantify"));
    CHECK(coreprefs::setUpdateMode(Mode::Install) && !coreprefs::modAutoUpdate("cuantify"));    // the other keys leave it alone
    CHECK(coreprefs::setModAutoUpdate("cuantify", true) && coreprefs::updateMode() == Mode::Install && coreprefs::modAutoUpdate("cuantify"));
    put(file, "{ \"autoUpdateOff\": \"terminal\" }");                              // not a list: everything on
    CHECK(coreprefs::modAutoUpdate("terminal"));
    put(file, "{ \"autoUpdateOff\": [\"a\", 3, null, \"b\"], \"later\": 1 }");      // odd entries are ignored
    CHECK(!coreprefs::modAutoUpdate("a") && !coreprefs::modAutoUpdate("b") && coreprefs::modAutoUpdate("c") && coreprefs::modAutoUpdate("3"));
    CHECK(coreprefs::setModAutoUpdate("c", false));                               // ... and dropped when it is written; other keys stay
    {
        json::Value v;
        std::string err;
        CHECK(json::parse(get(file), v, err) && v["autoUpdateOff"].size() == 3 && v["later"].num() == 1);
        CHECK(!coreprefs::modAutoUpdate("a") && !coreprefs::modAutoUpdate("c"));
    }
    CHECK(coreprefs::readModAutoUpdate(dir + L"\\none.json", "x") && coreprefs::writeModAutoUpdate(dir + L"\\none.json", "x", false) &&
          !coreprefs::readModAutoUpdate(dir + L"\\none.json", "x"));
    DeleteFileW((dir + L"\\none.json").c_str());

    // Restore defaults: what the Cubays section shows goes, a mod's own Auto update switch and unknown keys stay
    DeleteFileW(file.c_str());
    CHECK(coreprefs::atDefaults() && coreprefs::restoreDefaults() == coreprefs::Reset::Nothing && !exists(file));   // no file: nothing to do, none made
    put(file, "{ \"modsTab\": \"hidden\", \"updateMode\": \"install\", \"updateTarget\": \"fixes\", \"updateFrequency\": \"weekly\","
              " \"downloadMirrors\": \"https://m.example/\", \"autoUpdateOff\": [\"terminal\"], \"later\": 1 }");
    CHECK(!coreprefs::atDefaults());
    CHECK(coreprefs::restoreDefaults() == coreprefs::Reset::Done);
    CHECK(coreprefs::modsTabZone() == CU_ZONE_LOWER && coreprefs::updateMode() == Mode::Notify &&
          coreprefs::updateTarget() == AutoTarget::Latest && coreprefs::updateFrequency() == Frequency::Daily &&
          coreprefs::downloadMirrors().empty() && coreprefs::atDefaults());
    {
        json::Value v;
        std::string err;
        CHECK(json::parse(get(file), v, err) && v.size() == 2 && v["later"].num() == 1 && v["autoUpdateOff"].size() == 1);   // the keys are gone, not written as defaults
        CHECK(!coreprefs::modAutoUpdate("terminal") && coreprefs::modAutoUpdate("cuantify"));
    }
    CHECK(coreprefs::restoreDefaults() == coreprefs::Reset::Nothing);                       // again: nothing stored, file as it was
    CHECK(!exists(file + L".tmp"));
    {   // each key alone is enough for Done and for "not at default"; a value equal to the default counts as at default and is removed
        const char* odd[] = { "{ \"modsTab\": \"hidden\" }", "{ \"updateMode\": \"off\" }", "{ \"updateMode\": \"install\" }",
                              "{ \"updateTarget\": \"fixes\" }", "{ \"updateFrequency\": \"start\" }", "{ \"updateFrequency\": \"weekly\" }",
                              "{ \"downloadMirrors\": \"https://m.example/\" }", "{ \"updateCheck\": false }" };
        for (const char* t : odd) {
            put(file, t);
            CHECK(!coreprefs::atDefaults());
            CHECK(coreprefs::restoreDefaults() == coreprefs::Reset::Done && coreprefs::atDefaults() && coreprefs::updateMode() == Mode::Notify);
            CHECK(get(file).find('"') == std::string::npos);                                 // an empty object is left
        }
        put(file, "{ \"updateMode\": \"notify\", \"updateTarget\": \"latest\", \"modsTab\": \"lower\", \"updateFrequency\": \"daily\", \"downloadMirrors\": \"\" }");
        CHECK(coreprefs::atDefaults());                                                      // stored, but what the page shows is the default
        CHECK(coreprefs::restoreDefaults() == coreprefs::Reset::Done && get(file).find('"') == std::string::npos);
        put(file, "{ \"modsTab\": \"right\" }");                                             // a stored "right" shows as Lower: at default
        CHECK(coreprefs::atDefaults());
    }
    put(file, "{ \"updateCheck\": false, \"later\": 1 }");                                    // an earlier 1.0.0 build's switch reads as "off": removed too, or Off would stay
    CHECK(coreprefs::updateMode() == Mode::Off && coreprefs::restoreDefaults() == coreprefs::Reset::Done && coreprefs::updateMode() == Mode::Notify);
    {
        json::Value v;
        std::string err;
        CHECK(json::parse(get(file), v, err) && v.size() == 1 && v["later"].num() == 1);
    }
    put(file, "{ \"updateMode\": \"off\", ");                                                 // corrupt: aside as on any read, the defaults apply
    CHECK(coreprefs::restoreDefaults() == coreprefs::Reset::Nothing && !exists(file) && exists(file + L".corrupt"));
    DeleteFileW((file + L".corrupt").c_str());
    CreateDirectoryW(file.c_str(), nullptr);                                                   // a file that cannot be opened: left alone
    CHECK(coreprefs::restoreDefaults() == coreprefs::Reset::Failed && exists(file));
    RemoveDirectoryW(file.c_str());
    DeleteFileW(file.c_str());

    // the path-based calls behave the same on any file
    std::wstring other = dir + L"\\other.json";
    CHECK(coreprefs::readModsTabZone(other) == CU_ZONE_LOWER);
    CHECK(coreprefs::writeModsTabZone(other, 0) && coreprefs::readModsTabZone(other) == 0);

    DeleteFileW(file.c_str());
    DeleteFileW((file + L".corrupt").c_str());
    DeleteFileW(other.c_str());
    RemoveDirectoryW(dir.c_str());
    std::printf("coreprefs selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail == 0 ? 0 : 1;
}
