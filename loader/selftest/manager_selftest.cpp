// Offline selftest for mod-.zip validation, backslash separator normalization (#21),
// streaming extraction / size cap (#65), staged swap + applyStagedInstalls (#37),
// and Settings -> Mods install feedback formatting (#20).
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "miniz.h"
#include "manager_zip.h"

namespace {

int g_checks = 0;
int g_failed = 0;

void check(bool cond, const char* expr, int line)
{
    ++g_checks;
    if (!cond) {
        ++g_failed;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

struct ZipEntry {
    std::string name;
    std::string data;
};

bool writeZip(const std::wstring& path, const std::vector<ZipEntry>& entries)
{
    FILE* fp = _wfopen(path.c_str(), L"wb");
    if (!fp) return false;
    mz_zip_archive z{};
    if (!mz_zip_writer_init_cfile(&z, fp, 0)) { fclose(fp); return false; }
    bool ok = true;
    for (const auto& e : entries) {
        if (!mz_zip_writer_add_mem(&z, e.name.c_str(), e.data.data(), e.data.size(), MZ_BEST_SPEED)) {
            ok = false;
            break;
        }
    }
    if (ok && !mz_zip_writer_finalize_archive(&z)) ok = false;
    mz_zip_writer_end(&z);
    fclose(fp);
    return ok;
}

std::string readFile(const std::wstring& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

bool pathExists(const std::wstring& path)
{
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

void cleanDir(const std::wstring& dir)
{
    DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return;
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        if (attr & FILE_ATTRIBUTE_REPARSE_POINT) { RemoveDirectoryW(dir.c_str()); return; }
    } else {
        SetFileAttributesW(dir.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(dir.c_str());
        return;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            cleanDir(dir + L"\\" + fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

bool createJunction(const std::wstring& linkDir, const std::wstring& targetDir)
{
    std::wstring cmd = L"cmd.exe /c mklink /J \"" + linkDir + L"\" \"" + targetDir + L"\"";
    STARTUPINFOW si{ sizeof si };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    WaitForSingleObject(pi.hProcess, 10000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    DWORD attr = GetFileAttributesW(linkDir.c_str());
    return code == 0 && attr != INVALID_FILE_ATTRIBUTES &&
           (attr & FILE_ATTRIBUTE_DIRECTORY) && (attr & FILE_ATTRIBUTE_REPARSE_POINT);
}

// A program of a mod that is running (an MCP server, say): a copy of this self-test started with --hold.
struct Program {
    PROCESS_INFORMATION pi{};
    Program(const std::wstring& exe, const std::wstring& workDir)
    {
        std::wstring cmd = L"\"" + exe + L"\" --hold";
        STARTUPINFOW si{ sizeof si };
        if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, workDir.c_str(), &si, &pi))
            pi = {};
    }
    bool running() const { return pi.hProcess && WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT; }
    void stop()
    {
        if (!pi.hProcess) return;
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 10000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        pi = {};
    }
    ~Program() { stop(); }
};

// The folders in <mods>\.trash whose name starts with `prefix`.
std::vector<std::wstring> parked(const std::wstring& mods, const std::wstring& prefix)
{
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((mods + L"\\.trash\\" + prefix + L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do out.push_back(mods + L"\\.trash\\" + fd.cFileName); while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

} // namespace

int main(int argc, char** argv)
{
    using namespace cucu::manager;
    if (argc > 1 && !strcmp(argv[1], "--hold")) { Sleep(120000); return 0; }

    // 1. Mod id and path segment validators.
    CHECK(reservedModId("cubays"));
    CHECK(reservedModId("CUBAYS"));
    CHECK(reservedModId("cubays.ui"));
    CHECK(!reservedModId("cubays-helper"));
    CHECK(validModId("insert-rack"));
    CHECK(validModId("mod_1.2"));
    CHECK(!validModId(""));
    CHECK(!validModId("cubays"));
    CHECK(!validModId("cubays.ui"));
    CHECK(!validModId(".hidden"));
    CHECK(!validModId("bad."));
    CHECK(!validModId("CON"));
    CHECK(!validModId("nul.txt"));
    CHECK(validPathSegment("mod.json"));
    CHECK(!validPathSegment(".."));
    CHECK(!validPathSegment("."));
    CHECK(!validPathSegment("trail "));
    CHECK(!validPathSegment("trail."));
    CHECK(!validPathSegment("a:b"));
    CHECK(!validPathSegment("LPT1"));

    // Create an isolated temp root.
    wchar_t tmpBuf[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, tmpBuf);
    CHECK(n > 0 && n < MAX_PATH);
    std::wstring root = std::wstring(tmpBuf) + L"cubays-manager-selftest-" +
                        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    cleanDir(root);
    CHECK(CreateDirectoryW(root.c_str(), nullptr) != 0);
    std::wstring modsRoot = root + L"\\mods";
    CHECK(CreateDirectoryW(modsRoot.c_str(), nullptr) != 0);

    // 2. Forward-slash zip (cmake -E tar --format=zip style).
    {
        std::wstring z = root + L"\\fwd.zip";
        CHECK(writeZip(z, {
            { "demo-mod/", "" },
            { "demo-mod/mod.json", "{\"id\":\"demo-mod\",\"name\":\"Demo Mod\",\"version\":\"1.0.0\"}" },
            { "demo-mod/sub/", "" },
            { "demo-mod/sub/hello.txt", "world" },
        }));
        InstallZipResult r = installZipTo(z, modsRoot);
        CHECK(r.error.empty());
        CHECK(r.id == "demo-mod");
        CHECK(r.name == "Demo Mod");
        CHECK(r.version == "1.0.0");
        CHECK(!r.staged);
        CHECK(!r.replaced);
        CHECK(readFile(modsRoot + L"\\demo-mod\\sub\\hello.txt") == "world");
    }

    // 3. Backslash-separator zip (PowerShell Compress-Archive style, audit #21).
    {
        std::wstring z = root + L"\\bslash.zip";
        CHECK(writeZip(z, {
            { "bs-mod\\", "" },
            { "bs-mod\\mod.json", "{\"id\":\"bs-mod\",\"name\":\"Backslash Mod\",\"version\":\"0.2.0\"}" },
            { "bs-mod\\nested\\", "" },
            { "bs-mod\\nested\\payload.bin", "ABC123" },
        }));
        InstallZipResult r = installZipTo(z, modsRoot);
        CHECK(r.error.empty());
        CHECK(r.id == "bs-mod");
        CHECK(r.name == "Backslash Mod");
        CHECK(r.version == "0.2.0");
        CHECK(!r.staged);
        CHECK(readFile(modsRoot + L"\\bs-mod\\nested\\payload.bin") == "ABC123");
    }

    // 4. Overwrite existing unlocked mod folder removes stale files and sets replaced=true.
    {
        std::wstring z = root + L"\\demo-v2.zip";
        CHECK(writeZip(z, {
            { "demo-mod/mod.json", "{\"id\":\"demo-mod\",\"name\":\"Demo Mod\",\"version\":\"2.0.0\"}" },
            { "demo-mod/new.txt", "v2" },
        }));
        InstallZipResult r = installZipTo(z, modsRoot);
        CHECK(r.error.empty());
        CHECK(r.id == "demo-mod");
        CHECK(r.version == "2.0.0");
        CHECK(r.replaced);
        CHECK(!r.staged);
        CHECK(readFile(modsRoot + L"\\demo-mod\\new.txt") == "v2");
        CHECK(!pathExists(modsRoot + L"\\demo-mod\\sub\\hello.txt"));
    }

    // 5. Validation errors: missing file, non-zip, empty zip, missing mod.json, bad JSON, id mismatch,
    //    multi-top-folder, root file, path traversal, absolute path, reserved id, size cap, entry cap.
    {
        InstallZipResult r = installZipTo(root + L"\\does-not-exist.zip", modsRoot);
        CHECK(r.error == "cannot open file");
    }
    {
        std::wstring bad = root + L"\\notazip.zip";
        std::ofstream o(bad, std::ios::binary);
        o << "not a zip archive";
        o.close();
        InstallZipResult r = installZipTo(bad, modsRoot);
        CHECK(r.error == "not a zip file");
    }
    {
        std::wstring z = root + L"\\empty.zip";
        CHECK(writeZip(z, {}));
        InstallZipResult r = installZipTo(z, modsRoot);
        CHECK(r.error == "empty zip");
    }
    {
        std::wstring z = root + L"\\nomodjson.zip";
        CHECK(writeZip(z, { { "lonely/readme.txt", "hi" } }));
        InstallZipResult r = installZipTo(z, modsRoot);
        CHECK(r.error == "no lonely/mod.json");
    }
    {
        std::wstring z = root + L"\\badjson.zip";
        CHECK(writeZip(z, { { "broken/mod.json", "{not valid json" } }));
        InstallZipResult r = installZipTo(z, modsRoot);
        CHECK(r.error.rfind("mod.json: ", 0) == 0);
    }
    {
        std::wstring z = root + L"\\mismatch.zip";
        CHECK(writeZip(z, { { "folder-a/mod.json", "{\"id\":\"folder-b\"}" } }));
        InstallZipResult r = installZipTo(z, modsRoot);
        CHECK(r.error.find("does not match folder") != std::string::npos);
    }
    {
        std::wstring z = root + L"\\multi.zip";
        CHECK(writeZip(z, {
            { "one/mod.json", "{\"id\":\"one\"}" },
            { "two/other.txt", "x" },
        }));
        InstallZipResult r = installZipTo(z, modsRoot);
        CHECK(r.error == "zip has more than one top folder");
    }
    {
        std::wstring z = root + L"\\rootfile.zip";
        CHECK(writeZip(z, { { "mod.json", "{\"id\":\"x\"}" } }));
        InstallZipResult r = installZipTo(z, modsRoot);
        CHECK(r.error == "files must be inside one top folder");
    }
    {
        std::wstring z = root + L"\\trav.zip";
        CHECK(writeZip(z, {
            { "safe/mod.json", "{\"id\":\"safe\"}" },
            { "safe\\..\\escape.txt", "boom" },
        }));
        InstallZipResult r = installZipTo(z, modsRoot);
        CHECK(r.error.rfind("unsafe path in zip:", 0) == 0);
        CHECK(!pathExists(modsRoot + L"\\escape.txt"));
    }
    {
        std::wstring z = root + L"\\abs.zip";
        CHECK(writeZip(z, { { "\\abs\\mod.json", "{\"id\":\"abs\"}" } }));
        InstallZipResult r = installZipTo(z, modsRoot);
        CHECK(r.error == "absolute path in zip");
    }
    {
        std::wstring z = root + L"\\reserved.zip";
        CHECK(writeZip(z, { { "cubays/mod.json", "{\"id\":\"cubays\"}" } }));
        InstallZipResult r = installZipTo(z, modsRoot);
        CHECK(r.error.rfind("invalid mod id", 0) == 0);
    }
    {
        std::wstring z = root + L"\\big.zip";
        CHECK(writeZip(z, {
            { "cap-mod/mod.json", "{\"id\":\"cap-mod\"}" },
            { "cap-mod/blob.bin", std::string(128, 'X') },
        }));
        InstallZipOptions opts;
        opts.maxUncompressedBytes = 64;
        InstallZipResult r = installZipTo(z, modsRoot, opts);
        CHECK(r.error == "zip exceeds uncompressed size limit");
        CHECK(!pathExists(modsRoot + L"\\cap-mod"));
    }
    {
        std::wstring z = root + L"\\many.zip";
        CHECK(writeZip(z, {
            { "many-mod/mod.json", "{\"id\":\"many-mod\"}" },
            { "many-mod/a.txt", "a" },
            { "many-mod/b.txt", "b" },
        }));
        InstallZipOptions opts;
        opts.maxEntries = 2;
        InstallZipResult r = installZipTo(z, modsRoot, opts);
        CHECK(r.error == "zip has too many entries");
    }

    // 6. Locked existing folder -> staged install (#37) and applyStagedInstallsIn on next start.
    {
        std::wstring zV3 = root + L"\\demo-v3.zip";
        CHECK(writeZip(zV3, {
            { "demo-mod/mod.json", "{\"id\":\"demo-mod\",\"name\":\"Demo Mod\",\"version\":\"3.0.0\"}" },
            { "demo-mod/new.txt", "v3" },
        }));
        // Hold a file inside demo-mod open without FILE_SHARE_DELETE so MoveFileExW on demo-mod fails.
        std::wstring lockFile = modsRoot + L"\\demo-mod\\new.txt";
        HANDLE lockH = CreateFileW(lockFile.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(lockH != INVALID_HANDLE_VALUE);

        // When the mod is NOT loaded, a locked folder is an error and staging is cleaned up.
        {
            InstallZipOptions opts;
            opts.isModLoaded = [](const std::string&) { return false; };
            InstallZipResult r = installZipTo(zV3, modsRoot, opts);
            CHECK(r.error == "could not replace the existing mod folder");
            CHECK(!r.staged);
            CHECK(!pathExists(modsRoot + L"\\.staging\\demo-mod") && !pathExists(modsRoot + L"\\.staging\\.demo-mod.tmp"));
        }

        // When the mod IS loaded, the update stays staged for next startup.
        {
            InstallZipOptions opts;
            opts.isModLoaded = [](const std::string& id) { return id == "demo-mod"; };
            InstallZipResult r = installZipTo(zV3, modsRoot, opts);
            CHECK(r.error.empty());
            CHECK(r.id == "demo-mod");
            CHECK(r.staged);
            CHECK(r.replaced);
            CHECK(pathExists(modsRoot + L"\\.staging\\demo-mod\\new.txt") && !pathExists(modsRoot + L"\\.staging\\.demo-mod.tmp"));
            CHECK(readFile(modsRoot + L"\\demo-mod\\new.txt") == "v2");
        }

        // Release the lock (simulating Cubase restart), then applyStagedInstallsIn swaps v3 in.
        CloseHandle(lockH);
        int appliedCount = 0;
        std::string appliedId;
        bool appliedOk = false;
        appliedCount = applyStagedInstallsIn(modsRoot, [&](const std::string& id, bool ok, const std::string&) {
            appliedId = id;
            appliedOk = ok;
        });
        CHECK(appliedCount == 1);
        CHECK(appliedId == "demo-mod");
        CHECK(appliedOk);
        CHECK(readFile(modsRoot + L"\\demo-mod\\new.txt") == "v3");
        CHECK(!pathExists(modsRoot + L"\\.staging\\demo-mod"));
    }

    // 6a. stageOnly (the automatic update install): the new files wait in .staging, the installed mod is not touched, and
    //     the next start's applyStagedInstallsIn moves them in. Refused zips (wrong mod, a core that is too old) stage nothing.
    {
        std::wstring zV1 = root + L"\\stage-v1.zip";
        CHECK(writeZip(zV1, {
            { "stage-mod/mod.json", "{\"id\":\"stage-mod\",\"name\":\"Stage Mod\",\"version\":\"1.0.0\"}" },
            { "stage-mod/new.txt", "v1" },
        }));
        CHECK(installZipTo(zV1, modsRoot).error.empty());
        std::wstring zV2 = root + L"\\stage-v2.zip";
        CHECK(writeZip(zV2, {
            { "stage-mod/mod.json", "{\"id\":\"stage-mod\",\"name\":\"Demo Mod\",\"version\":\"2.0.0\",\"minCubays\":\"1.0.0\"}" },
            { "stage-mod/new.txt", "v2" },
        }));
        {
            InstallZipOptions opts;
            opts.stageOnly = true;
            opts.expectId = "other-mod";
            InstallZipResult r = installZipTo(zV2, modsRoot, opts);
            CHECK(r.error == "this zip is the mod 'stage-mod', not 'other-mod'");
            CHECK(!pathExists(modsRoot + L"\\.staging\\stage-mod"));
        }
        {
            InstallZipOptions opts;
            opts.stageOnly = true;
            opts.checkMinCubays = [](const std::string& need) { return "needs Cubays " + need + " or newer (this is 0.9.0)"; };
            InstallZipResult r = installZipTo(zV2, modsRoot, opts);
            CHECK(r.error == "needs Cubays 1.0.0 or newer (this is 0.9.0)");
            CHECK(!pathExists(modsRoot + L"\\.staging\\stage-mod"));
            CHECK(readFile(modsRoot + L"\\stage-mod\\new.txt") == "v1");
        }
        {
            InstallZipOptions opts;
            opts.stageOnly = true;
            opts.expectId = "stage-mod";
            opts.checkMinCubays = [](const std::string&) { return std::string(); };
            InstallZipResult r = installZipTo(zV2, modsRoot, opts);
            CHECK(r.error.empty() && r.id == "stage-mod" && r.version == "2.0.0" && r.minCubays == "1.0.0");
            CHECK(r.staged && r.replaced && r.previousVersion.empty() == false);
            CHECK(readFile(modsRoot + L"\\.staging\\stage-mod\\new.txt") == "v2");
            CHECK(readFile(modsRoot + L"\\stage-mod\\new.txt") == "v1");            // the installed mod is untouched
        }
        int applied = 0;
        std::string appliedId;
        applyStagedInstallsIn(modsRoot, [&](const std::string& id, bool ok, const std::string&) { appliedId = id; applied += ok ? 1 : 0; });
        CHECK(applied == 1 && appliedId == "stage-mod");
        CHECK(readFile(modsRoot + L"\\stage-mod\\new.txt") == "v2");
        CHECK(!pathExists(modsRoot + L"\\.staging\\stage-mod"));
        // Cancel while it stages: nothing stays in .staging (not even a half-made folder or an older staged copy), the installed mod
        // is untouched, and it is no error
        {
            std::atomic<bool> cancel{ true };
            InstallZipOptions opts;
            opts.stageOnly = true;
            opts.cancel = &cancel;
            InstallZipResult r = installZipTo(zV1, modsRoot, opts);
            CHECK(r.cancelled && r.error.empty() && !r.staged);
            CHECK(!pathExists(modsRoot + L"\\.staging\\stage-mod") && readFile(modsRoot + L"\\stage-mod\\new.txt") == "v2");
            cancel = false;                                  // the same options without the flag set stage as before
            r = installZipTo(zV1, modsRoot, opts);
            CHECK(!r.cancelled && r.error.empty() && r.staged && readFile(modsRoot + L"\\.staging\\stage-mod\\new.txt") == "v1");
            opts.checkMinCubays = [&](const std::string&) { cancel = true; return std::string(); };   // set after the zip was checked, before the files
            r = installZipTo(zV2, modsRoot, opts);
            CHECK(r.cancelled && r.error.empty() && !r.staged);
            CHECK(!pathExists(modsRoot + L"\\.staging\\stage-mod") && readFile(modsRoot + L"\\stage-mod\\new.txt") == "v2");
        }
        // a mod that is not installed yet is staged the same way
        std::wstring zNew = root + L"\\fresh-stage.zip";
        CHECK(writeZip(zNew, { { "fresh-stage/mod.json", "{\"id\":\"fresh-stage\",\"name\":\"Fresh\",\"version\":\"1.0.0\"}" } }));
        {
            InstallZipOptions opts;
            opts.stageOnly = true;
            InstallZipResult r = installZipTo(zNew, modsRoot, opts);
            CHECK(r.error.empty() && r.staged && !r.replaced);
            CHECK(pathExists(modsRoot + L"\\.staging\\fresh-stage\\mod.json") && !pathExists(modsRoot + L"\\fresh-stage"));
        }
        applyStagedInstallsIn(modsRoot);
        CHECK(pathExists(modsRoot + L"\\fresh-stage\\mod.json") && !pathExists(modsRoot + L"\\.staging\\fresh-stage"));
        removeModFolder(modsRoot, "fresh-stage");
        removeModFolder(modsRoot, "stage-mod");
    }

    // 6a2. A staging that is not a complete extraction (a cancel whose clean-up failed, Cubase quit while unpacking, a crash)
    //      must never replace the working mod: the extraction happens in a dot-prefixed .tmp folder that takes the staging
    //      name only when complete, and applyStagedInstallsIn refuses (and deletes) a staged folder whose mod.json is
    //      missing, unreadable or names another id.
    {
        std::wstring zP1 = root + L"\\part-v1.zip", zP2 = root + L"\\part-v2.zip";
        CHECK(writeZip(zP1, {
            { "part-mod/mod.json", "{\"id\":\"part-mod\",\"name\":\"Part Mod\",\"version\":\"1.0.0\"}" },
            { "part-mod/live.txt", "v1" },
        }));
        CHECK(writeZip(zP2, {
            { "part-mod/mod.json", "{\"id\":\"part-mod\",\"name\":\"Part Mod\",\"version\":\"2.0.0\"}" },
            { "part-mod/live.txt", "v2" },
        }));
        CHECK(installZipTo(zP1, modsRoot).error.empty());
        std::wstring stagingRoot = modsRoot + L"\\.staging";
        std::wstring part = stagingRoot + L"\\part-mod", tmp = stagingRoot + L"\\.part-mod.tmp";
        auto write = [](const std::wstring& path, const char* text) { std::ofstream(path, std::ios::binary) << text; };
        auto applyAll = [&](int* applied, std::vector<std::string>* details) {
            *applied = applyStagedInstallsIn(modsRoot, [&](const std::string&, bool, const std::string& d) { if (details) details->push_back(d); });
        };

        // a complete staging leaves no .tmp behind, and a stale .tmp from an earlier run is replaced, never merged in
        CHECK(CreateDirectoryW(stagingRoot.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
        CHECK(CreateDirectoryW(tmp.c_str(), nullptr) != 0);
        write(tmp + L"\\stale.txt", "stale");
        {
            InstallZipOptions opts;
            opts.stageOnly = true;
            InstallZipResult r = installZipTo(zP2, modsRoot, opts);
            CHECK(r.error.empty() && r.staged);
            CHECK(!pathExists(tmp));
            CHECK(readFile(part + L"\\live.txt") == "v2" && !pathExists(part + L"\\stale.txt"));
            // cancelled or refused: neither a .tmp nor a staging is left
            std::atomic<bool> cancel{ true };
            opts.cancel = &cancel;
            r = installZipTo(zP2, modsRoot, opts);
            CHECK(r.cancelled && !pathExists(tmp) && !pathExists(part));
        }
        int applied = 0;
        std::vector<std::string> details;
        {
            InstallZipOptions opts;
            opts.stageOnly = true;
            CHECK(installZipTo(zP2, modsRoot, opts).staged);
        }
        applyAll(&applied, &details);
        CHECK(applied == 1 && details.size() == 1 && details[0].empty());
        CHECK(readFile(modsRoot + L"\\part-mod\\live.txt") == "v2" && !pathExists(part));

        // an unfinished .tmp (extraction cut short) is deleted at the start and never applied
        CHECK(CreateDirectoryW(tmp.c_str(), nullptr) != 0);
        write(tmp + L"\\mod.json", "{\"id\":\"part-mod\",\"version\":\"9.0.0\"}");
        write(tmp + L"\\live.txt", "v9");
        details.clear();
        applyAll(&applied, &details);
        CHECK(applied == 0 && details.empty() && !pathExists(tmp) && !pathExists(part));
        CHECK(readFile(modsRoot + L"\\part-mod\\live.txt") == "v2");

        // a staged folder with no mod.json (half of an extraction under the staging name): refused, deleted, the mod stays
        CHECK(CreateDirectoryW(part.c_str(), nullptr) != 0);
        write(part + L"\\live.txt", "v9");
        details.clear();
        applyAll(&applied, &details);
        CHECK(applied == 0 && details.size() == 1 && details[0].find("incomplete staged folder refused and deleted") == 0);
        CHECK(!pathExists(part) && readFile(modsRoot + L"\\part-mod\\live.txt") == "v2");

        // an unreadable mod.json, a root that is not an object, and an id that is not the folder's: the same
        const char* const badManifests[] = { "{broken", "[1,2]", "{\"id\":\"other-mod\",\"version\":\"9.0.0\"}", "{\"version\":\"9.0.0\"}", "" };
        for (const char* m : badManifests) {
            CHECK(CreateDirectoryW(part.c_str(), nullptr) != 0);
            write(part + L"\\mod.json", m);
            write(part + L"\\live.txt", "v9");
            details.clear();
            applyAll(&applied, &details);
            CHECK(applied == 0 && details.size() == 1 && !details[0].empty());
            CHECK(!pathExists(part) && readFile(modsRoot + L"\\part-mod\\live.txt") == "v2");
        }

        // a bad one next to a good one: only the good one is applied
        std::wstring good = stagingRoot + L"\\good-stage";
        CHECK(CreateDirectoryW(good.c_str(), nullptr) != 0);
        write(good + L"\\mod.json", "{\"id\":\"good-stage\",\"version\":\"1.0.0\"}");
        CHECK(CreateDirectoryW(part.c_str(), nullptr) != 0);
        write(part + L"\\live.txt", "v9");
        applyAll(&applied, nullptr);
        CHECK(applied == 1 && pathExists(modsRoot + L"\\good-stage\\mod.json") && !pathExists(good) && !pathExists(part));
        CHECK(readFile(modsRoot + L"\\part-mod\\live.txt") == "v2");
        removeModFolder(modsRoot, "good-stage");
        removeModFolder(modsRoot, "part-mod");
    }

    // 6b. Malicious dot / parent top folders ("..", ".", "...") must NEVER delete modsRoot,
    //     existing installed mods, or unrelated entries in .staging (rework1 HIGH).
    {
        std::wstring keepStage = modsRoot + L"\\.staging\\keep-me";
        CHECK(CreateDirectoryW((modsRoot + L"\\.staging").c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
        CHECK(CreateDirectoryW(keepStage.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
        {
            std::ofstream m(keepStage + L"\\marker.txt", std::ios::binary);
            m << "stay";
        }
        const std::vector<std::pair<std::wstring, std::vector<ZipEntry>>> badTops = {
            { root + L"\\top-dotdot.zip",    { { "../x.txt", "boom" } } },
            { root + L"\\top-dotdot-bs.zip", { { "..\\x.txt", "boom" } } },
            { root + L"\\top-dot.zip",       { { "./mod.json", "{\"id\":\".\"}" } } },
            { root + L"\\top-dots.zip",      { { ".../mod.json", "{\"id\":\"...\"}" } } },
        };
        for (const auto& [zp, entries] : badTops) {
            CHECK(writeZip(zp, entries));
            InstallZipResult r = installZipTo(zp, modsRoot);
            CHECK(!r.error.empty());
            CHECK(pathExists(modsRoot));
            CHECK(readFile(modsRoot + L"\\demo-mod\\new.txt") == "v3");
            CHECK(readFile(keepStage + L"\\marker.txt") == "stay");
        }
        cleanDir(keepStage);
    }

    // 6c. Replacing a junctioned mods\<id> folder must unlink only the junction in .trash
    //     and never recurse into or delete the junction target's contents (rework1 MED).
    {
        std::wstring targetDir = root + L"\\junction-target";
        CHECK(CreateDirectoryW(targetDir.c_str(), nullptr) != 0);
        {
            std::ofstream f(targetDir + L"\\precious.txt", std::ios::binary);
            f << "do-not-delete";
        }
        std::wstring juncMod = modsRoot + L"\\junc-mod";
        CHECK(createJunction(juncMod, targetDir));

        std::wstring zJunc = root + L"\\junc-mod.zip";
        CHECK(writeZip(zJunc, {
            { "junc-mod/mod.json", "{\"id\":\"junc-mod\",\"name\":\"Junc Mod\",\"version\":\"1.0.0\"}" },
            { "junc-mod/fresh.txt", "new-content" },
        }));
        InstallZipResult r = installZipTo(zJunc, modsRoot);
        CHECK(r.error.empty());
        CHECK(r.id == "junc-mod");
        CHECK(r.replaced);
        CHECK(!r.staged);
        DWORD newAttr = GetFileAttributesW(juncMod.c_str());
        CHECK(newAttr != INVALID_FILE_ATTRIBUTES && (newAttr & FILE_ATTRIBUTE_DIRECTORY) &&
              !(newAttr & FILE_ATTRIBUTE_REPARSE_POINT));
        CHECK(readFile(juncMod + L"\\fresh.txt") == "new-content");
        CHECK(pathExists(targetDir));
        CHECK(readFile(targetDir + L"\\precious.txt") == "do-not-delete");
    }

    // 6d. swapStagedFolder rollback: success restores live; failure reports .trash path (rework1 LOW).
    {
        std::wstring live = modsRoot + L"\\rb-mod";
        std::wstring staged = modsRoot + L"\\.staging\\rb-mod";
        CHECK(CreateDirectoryW(live.c_str(), nullptr) != 0);
        CHECK(CreateDirectoryW((modsRoot + L"\\.staging").c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
        CHECK(CreateDirectoryW(staged.c_str(), nullptr) != 0);
        { std::ofstream f(live + L"\\orig.txt", std::ios::binary); f << "orig"; }
        { std::ofstream f(staged + L"\\next.txt", std::ios::binary); f << "next"; }

        // Rollback succeeds when staged -> live fails.
        int step = 0;
        std::string err;
        bool rbFailed = false;
        bool ok = swapStagedFolder(modsRoot, staged, live, &err, &rbFailed,
                                   [&](const std::wstring& a, const std::wstring& b) {
                                       ++step;
                                       if (step == 2) return false;
                                       return moveDirRetrying(a, b);
                                   });
        CHECK(!ok);
        CHECK(!rbFailed);
        CHECK(err.empty());
        CHECK(readFile(live + L"\\orig.txt") == "orig");

        // Rollback failure reports the .trash path where the previous folder remains.
        step = 0;
        err.clear();
        rbFailed = false;
        std::wstring trashedPath;
        ok = swapStagedFolder(modsRoot, staged, live, &err, &rbFailed,
                              [&](const std::wstring& a, const std::wstring& b) {
                                  ++step;
                                  if (step == 1) {
                                      trashedPath = b;
                                      return moveDirRetrying(a, b);
                                  }
                                  return false;   // both staged->live and rollback old->live fail
                              });
        CHECK(!ok);
        CHECK(rbFailed);
        CHECK(err.find("rollback failed") != std::string::npos);
        CHECK(err.find(".trash\\rb-mod-") != std::string::npos);
        CHECK(!trashedPath.empty() && readFile(trashedPath + L"\\orig.txt") == "orig");
    }

    // 6e. A file held open for a moment (a scanner such as anti-virus or the search indexer opening what was just written; the
    //     folder rename is refused with access denied meanwhile): moves and deletes try again for a short while and go through.
    //     A file that stays open still fails, as the locked-folder checks above show.
    {
        // Opens `file` without delete sharing (the way a scanner blocks a folder rename) and closes it after `ms`.
        auto holdFor = [](const std::wstring& file, DWORD ms) {
            HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            return std::make_pair(h != INVALID_HANDLE_VALUE, std::thread([h, ms] { Sleep(ms); CloseHandle(h); }));
        };
        auto mkMod = [&](const std::string& id, const char* text) {
            std::wstring d = modsRoot + L"\\" + std::wstring(id.begin(), id.end());
            CreateDirectoryW(d.c_str(), nullptr);
            std::ofstream(d + L"\\mod.json", std::ios::binary) << "{\"id\":\"" << id << "\",\"version\":\"1.0.0\"}";
            std::ofstream(d + L"\\data.txt", std::ios::binary) << text;
            return d;
        };

        std::wstring a = mkMod("blink-move", "a");
        {
            auto [held, t] = holdFor(a + L"\\data.txt", 100);
            CHECK(held);
            CHECK(moveDirRetrying(a, a + L"-moved"));
            t.join();
        }
        CHECK(!pathExists(a) && readFile(a + L"-moved\\data.txt") == "a");
        cleanDir(a + L"-moved");

        // the install over a mod that is not loaded replaces it instead of failing with "could not replace"
        std::wstring b = mkMod("blink-mod", "v1");
        std::wstring z = root + L"\\blink-mod.zip";
        CHECK(writeZip(z, { { "blink-mod/mod.json", "{\"id\":\"blink-mod\",\"version\":\"2.0.0\"}" }, { "blink-mod/data.txt", "v2" } }));
        {
            auto [held, t] = holdFor(b + L"\\data.txt", 100);
            CHECK(held);
            InstallZipOptions opts;
            opts.isModLoaded = [](const std::string&) { return false; };
            InstallZipResult r = installZipTo(z, modsRoot, opts);
            t.join();
            CHECK(r.error.empty() && r.replaced && !r.staged);
        }
        CHECK(readFile(b + L"\\data.txt") == "v2" && !pathExists(modsRoot + L"\\.staging\\.blink-mod.tmp"));

        // the uninstall moves it to .trash and deletes it there
        {
            auto [held, t] = holdFor(b + L"\\data.txt", 100);
            CHECK(held);
            RemoveOutcome r = removeModFolder(modsRoot, "blink-mod");
            t.join();
            CHECK(r.result == RemoveResult::Removed && !r.leftover && r.error.empty());
        }
        CHECK(!pathExists(b));
    }

    // 7. Install feedback formatting (#20, #37, #66) in English and Chinese.
    {
        InstallZipResult errRes;
        errRes.error = "no foo/mod.json";
        InstallFeedback enErr = formatInstallFeedback(errRes, false, false);
        CHECK(enErr.isError);
        CHECK(enErr.openLogOnSecondary);
        CHECK(enErr.canvasMessage == "Install failed: no foo/mod.json");
        CHECK(enErr.dialogText.find("no foo/mod.json") != std::string::npos);
        CHECK(enErr.dialogText.find('\n') == std::string::npos);
        CHECK(enErr.primaryButton == "OK");
        CHECK(enErr.secondaryButton == "Open Log");

        InstallFeedback zhErr = formatInstallFeedback(errRes, false, true);
        CHECK(zhErr.isError);
        CHECK(zhErr.openLogOnSecondary);
        CHECK(zhErr.dialogText.find("no foo/mod.json") != std::string::npos);
        CHECK(zhErr.primaryButton != "OK");

        InstallZipResult liveRes;
        liveRes.id = "insert-rack";
        liveRes.name = "Insert Rack";
        liveRes.version = "0.16.0";
        InstallFeedback enLive = formatInstallFeedback(liveRes, false, false);
        CHECK(!enLive.isError);
        CHECK(!enLive.openLogOnSecondary);
        CHECK(enLive.canvasMessage.find("loads in a moment") != std::string::npos);
        CHECK(enLive.dialogText.find("Insert Rack v0.16.0") != std::string::npos);
        CHECK(enLive.secondaryButton == "Mods Folder");

        InstallZipResult stagedRes = liveRes;
        stagedRes.staged = true;
        InstallFeedback enStaged = formatInstallFeedback(stagedRes, false, false);
        CHECK(!enStaged.isError);
        CHECK(enStaged.canvasMessage.find("Restart Cubase") != std::string::npos);
        CHECK(enStaged.dialogText.find("Restart Cubase") != std::string::npos);

        InstallFeedback enHooks = formatInstallFeedback(liveRes, true, false);
        CHECK(!enHooks.isError);
        CHECK(enHooks.dialogText.find("Restart Cubase") != std::string::npos);

        InstallFeedback zhStaged = formatInstallFeedback(stagedRes, false, true);
        CHECK(!zhStaged.isError);
        CHECK(zhStaged.dialogText.find("Cubase") != std::string::npos);
    }

    // 8. Version compare and install-over-installed confirmation (audit #66).
    CHECK(compareModVersions("2.0.0", "1.0.0") == VersionOrder::Newer);
    CHECK(compareModVersions("1.0.0", "2.0.0") == VersionOrder::Older);
    CHECK(compareModVersions("1.2.3", "1.2.3") == VersionOrder::Same);
    CHECK(compareModVersions("1.10.0", "1.9.0") == VersionOrder::Newer);       // numeric, not text
    CHECK(compareModVersions("1.0", "1.0.0") == VersionOrder::Same);
    CHECK(compareModVersions("v1.0.1", "1.0.0") == VersionOrder::Newer);
    CHECK(compareModVersions("0.16.3", "0.16.10") == VersionOrder::Older);
    CHECK(compareModVersions("1.0.0-beta", "1.0.0") == VersionOrder::Older);
    CHECK(compareModVersions("1.0.0", "1.0.0-beta") == VersionOrder::Newer);
    CHECK(compareModVersions("1.0.0-beta", "1.0.0-rc") == VersionOrder::Older);
    CHECK(compareModVersions("1.0.0+b5", "1.0.0+b9") == VersionOrder::Same);   // build metadata ignored
    CHECK(compareModVersions("", "1.0.0") == VersionOrder::Unknown);
    CHECK(compareModVersions("1.0.0", "") == VersionOrder::Unknown);
    CHECK(compareModVersions("", "") == VersionOrder::Unknown);
    CHECK(compareModVersions("nightly", "1.0.0") == VersionOrder::Unknown);
    CHECK(compareModVersions("nightly", "Nightly") == VersionOrder::Same);

    // Pre-release identifiers: per dot segment, numbers by value (SemVer 11, audit #66 review 66-03).
    CHECK(compareModVersions("1.0.0-beta.2", "1.0.0-beta.10") == VersionOrder::Older);
    CHECK(compareModVersions("1.0.0-beta.10", "1.0.0-beta.2") == VersionOrder::Newer);
    CHECK(compareModVersions("1.0.0-beta.2", "1.0.0-beta.2") == VersionOrder::Same);
    CHECK(compareModVersions("1.0.0-beta", "1.0.0-beta.1") == VersionOrder::Older);       // a shorter list is lower
    CHECK(compareModVersions("1.0.0-beta.1", "1.0.0-beta.alpha") == VersionOrder::Older);  // numeric below alphanumeric
    CHECK(compareModVersions("1.0.0-rc.1", "1.0.0-beta.11") == VersionOrder::Newer);
    {
        const char* chain[] = { "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta", "1.0.0-beta.2",
                                "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0" };     // the SemVer 11 example
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 8; ++j)
                CHECK(compareModVersions(chain[i], chain[j]) ==
                      (i < j ? VersionOrder::Older : i > j ? VersionOrder::Newer : VersionOrder::Same));
    }

    // Strict parsing: what cannot be ranked reliably is Unknown (review 66-05).
    CHECK(compareModVersions("1.0.0", "1234567890123456789.0.0") == VersionOrder::Unknown);      // 19 digits
    CHECK(compareModVersions("1234567890123456789", "1234567890123456780") == VersionOrder::Unknown);
    CHECK(compareModVersions("1.0.0-beta.1234567890123456789", "1.0.0-beta.2") == VersionOrder::Unknown);
    CHECK(compareModVersions("999999999999999999.0.0", "1.0.0") == VersionOrder::Newer);        // 18 digits still fit
    CHECK(compareModVersions("1.0.0beta", "1.0.0") == VersionOrder::Unknown);                   // not '-' separated
    CHECK(compareModVersions("1.0.", "1.0.0") == VersionOrder::Unknown);
    CHECK(compareModVersions("1.0.0-", "1.0.0") == VersionOrder::Unknown);
    CHECK(compareModVersions("1.0.0-a..b", "1.0.0") == VersionOrder::Unknown);
    CHECK(compareModVersions("1.0.0 beta", "1.0.0") == VersionOrder::Unknown);
    CHECK(compareModVersions("1.0.0+", "1.0.0") == VersionOrder::Unknown);
    CHECK(compareModVersions("1..0", "1.0.0") == VersionOrder::Unknown);
    CHECK(compareModVersions("1.0.0beta", "1.0.0beta") == VersionOrder::Same);                  // equal text still is

    {
        OverwriteInfo i;
        i.id = "ow-mod";
        i.name = "Overwrite Mod";
        i.installedVersion = "2.0.0";
        i.incomingVersion = "1.0.0";
        i.order = VersionOrder::Older;
        OverwritePrompt older = formatOverwritePrompt(i, false);
        CHECK(older.warning && older.cancelFirst);
        CHECK(older.text.find("1.0.0") != std::string::npos && older.text.find("2.0.0") != std::string::npos);
        CHECK(older.text.find("older") != std::string::npos);
        CHECK(older.text.find("\"Overwrite Mod\"") != std::string::npos);
        CHECK(older.confirmButton == "Install Older Version" && older.cancelButton == "Cancel");
        OverwritePrompt olderZh = formatOverwritePrompt(i, true);
        CHECK(olderZh.warning && olderZh.cancelFirst);
        CHECK(olderZh.text.find("1.0.0") != std::string::npos && olderZh.text.find("2.0.0") != std::string::npos);
        CHECK(olderZh.text.find("Overwrite Mod") != std::string::npos);
        CHECK(olderZh.confirmButton != older.confirmButton && olderZh.cancelButton != "Cancel");

        i.order = VersionOrder::Newer;
        i.installedVersion = "1.0.0";
        i.incomingVersion = "2.0.0";
        OverwritePrompt newer = formatOverwritePrompt(i, false);
        CHECK(!newer.warning && !newer.cancelFirst);
        CHECK(newer.text.find("1.0.0") != std::string::npos && newer.text.find("2.0.0") != std::string::npos);
        CHECK(newer.text.find("older") == std::string::npos);
        CHECK(newer.confirmButton == "Replace");

        i.order = VersionOrder::Same;
        i.incomingVersion = "1.0.0";
        CHECK(formatOverwritePrompt(i, false).confirmButton == "Reinstall");

        // Equal by comparison but written differently: both strings are shown (review 66-05).
        i.installedVersion = "1.0.0+b9";
        i.incomingVersion = "1.0.0+b5";
        i.order = compareModVersions(i.incomingVersion, i.installedVersion);
        CHECK(i.order == VersionOrder::Same);
        OverwritePrompt both = formatOverwritePrompt(i, false);
        CHECK(both.text.find("1.0.0+b9") != std::string::npos && both.text.find("1.0.0+b5") != std::string::npos);
        OverwritePrompt bothZh = formatOverwritePrompt(i, true);
        CHECK(bothZh.text.find("1.0.0+b9") != std::string::npos && bothZh.text.find("1.0.0+b5") != std::string::npos);

        // The Yes/No-less fallback box: OK / Cancel, only OK goes on, a downgrade defaults to Cancel (review 66-07).
        OverwritePrompt down = older, up = newer;
        unsigned dStyle = overwriteFallbackBoxStyle(down), uStyle = overwriteFallbackBoxStyle(up);
        CHECK((dStyle & MB_TYPEMASK) == MB_OKCANCEL && (uStyle & MB_TYPEMASK) == MB_OKCANCEL);
        CHECK((dStyle & MB_DEFMASK) == MB_DEFBUTTON2);
        CHECK((uStyle & MB_DEFMASK) == MB_DEFBUTTON1);
        CHECK(overwriteFallbackAccepted(IDOK));
        CHECK(!overwriteFallbackAccepted(IDCANCEL));
        CHECK(!overwriteFallbackAccepted(IDYES));
        CHECK(!overwriteFallbackAccepted(0));

        i.order = VersionOrder::Unknown;
        i.installedVersion.clear();
        OverwritePrompt unk = formatOverwritePrompt(i, false);
        CHECK(!unk.warning && unk.text.find("version unknown") != std::string::npos);
    }

    {
        // Fresh install: the callback is not asked.
        std::wstring zOld = root + L"\\ow-v1.zip";
        std::wstring zNew = root + L"\\ow-v2.zip";
        CHECK(writeZip(zOld, {
            { "ow-mod/mod.json", "{\"id\":\"ow-mod\",\"name\":\"Overwrite Mod\",\"version\":\"1.0.0\"}" },
            { "ow-mod/payload.txt", "one" },
        }));
        CHECK(writeZip(zNew, {
            { "ow-mod/mod.json", "{\"id\":\"ow-mod\",\"name\":\"Overwrite Mod\",\"version\":\"2.0.0\"}" },
            { "ow-mod/payload.txt", "two" },
        }));
        int asked = 0;
        InstallZipOptions opts;
        opts.confirmOverwrite = [&](const OverwriteInfo&) { ++asked; return true; };
        InstallZipResult r = installZipTo(zNew, modsRoot, opts);
        CHECK(r.error.empty() && !r.cancelled && !r.replaced);
        CHECK(asked == 0);
        CHECK(r.previousVersion.empty());
        CHECK(readFile(modsRoot + L"\\ow-mod\\payload.txt") == "two");

        // Older zip over the newer install, answer No: nothing changes, no staging left behind.
        OverwriteInfo seen;
        opts.confirmOverwrite = [&](const OverwriteInfo& i) { ++asked; seen = i; return false; };
        r = installZipTo(zOld, modsRoot, opts);
        CHECK(asked == 1);
        CHECK(seen.id == "ow-mod" && seen.name == "Overwrite Mod");
        CHECK(seen.installedVersion == "2.0.0" && seen.incomingVersion == "1.0.0");
        CHECK(seen.order == VersionOrder::Older);
        CHECK(r.cancelled && r.error.empty() && !r.replaced && !r.staged);
        CHECK(r.previousVersion == "2.0.0");
        CHECK(readFile(modsRoot + L"\\ow-mod\\payload.txt") == "two");
        CHECK(readFile(modsRoot + L"\\ow-mod\\mod.json").find("2.0.0") != std::string::npos);
        CHECK(!pathExists(modsRoot + L"\\.staging\\ow-mod"));

        // Same zip, answer Yes: replaced, previous version reported.
        opts.confirmOverwrite = [&](const OverwriteInfo& i) { ++asked; seen = i; return true; };
        r = installZipTo(zOld, modsRoot, opts);
        CHECK(asked == 2);
        CHECK(!r.cancelled && r.error.empty() && r.replaced);
        CHECK(r.id == "ow-mod" && r.version == "1.0.0" && r.previousVersion == "2.0.0");
        CHECK(readFile(modsRoot + L"\\ow-mod\\payload.txt") == "one");

        // Newer zip over the older install, answer Yes.
        r = installZipTo(zNew, modsRoot, opts);
        CHECK(asked == 3);
        CHECK(seen.order == VersionOrder::Newer && seen.installedVersion == "1.0.0");
        CHECK(!r.cancelled && r.replaced && r.previousVersion == "1.0.0");
        CHECK(readFile(modsRoot + L"\\ow-mod\\payload.txt") == "two");

        // A broken zip never reaches the question.
        std::wstring zBad = root + L"\\ow-bad.zip";
        CHECK(writeZip(zBad, { { "ow-mod/readme.txt", "no manifest" } }));
        r = installZipTo(zBad, modsRoot, opts);
        CHECK(asked == 3 && !r.error.empty() && !r.cancelled);

        // An unreadable installed mod.json: the question still comes, with an unknown installed version.
        {
            std::ofstream f(modsRoot + L"\\ow-mod\\mod.json", std::ios::binary | std::ios::trunc);
            f << "{broken";
        }
        opts.confirmOverwrite = [&](const OverwriteInfo& i) { ++asked; seen = i; return false; };
        r = installZipTo(zOld, modsRoot, opts);
        CHECK(asked == 4 && r.cancelled);
        CHECK(seen.installedVersion.empty() && seen.order == VersionOrder::Unknown);
        CHECK(readFile(modsRoot + L"\\ow-mod\\payload.txt") == "two");

        // A staged copy of the same id is left alone by a cancelled install (nothing is staged or deleted).
        CHECK(CreateDirectoryW((modsRoot + L"\\.staging").c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
        CHECK(CreateDirectoryW((modsRoot + L"\\.staging\\ow-mod").c_str(), nullptr) != 0);
        { std::ofstream f(modsRoot + L"\\.staging\\ow-mod\\pending.txt", std::ios::binary); f << "pending"; }
        r = installZipTo(zOld, modsRoot, opts);
        CHECK(r.cancelled);
        CHECK(readFile(modsRoot + L"\\.staging\\ow-mod\\pending.txt") == "pending");
        cleanDir(modsRoot + L"\\.staging\\ow-mod");

        // Two manifests under one id (also by case or separator) are refused before any question (review 66-06).
        std::wstring zDup = root + L"\\ow-dup.zip";
        CHECK(writeZip(zDup, {
            { "ow-mod/mod.json", "{\"id\":\"ow-mod\",\"version\":\"9.0.0\"}" },
            { "ow-mod/MOD.JSON", "{\"id\":\"ow-mod\",\"version\":\"0.0.1\"}" },
        }));
        int askedBefore = asked;
        r = installZipTo(zDup, modsRoot, opts);
        CHECK(r.error == "zip has more than one mod.json" && !r.cancelled);
        CHECK(asked == askedBefore);
        CHECK(readFile(modsRoot + L"\\ow-mod\\payload.txt") == "two");
        CHECK(writeZip(zDup, {
            { "ow-mod/mod.json", "{\"id\":\"ow-mod\",\"version\":\"9.0.0\"}" },
            { "ow-mod\\mod.json", "{\"id\":\"ow-mod\",\"version\":\"0.0.1\"}" },
        }));
        r = installZipTo(zDup, modsRoot, opts);
        CHECK(r.error == "zip has more than one mod.json");
    }

    // 8b. Feedback for an update: names the replaced version; a mod the user switched off stays off.
    {
        InstallZipResult upd;
        upd.id = "ow-mod";
        upd.name = "Overwrite Mod";
        upd.version = "2.0.0";
        upd.previousVersion = "1.0.0";
        upd.replaced = true;
        InstallFeedback fb = formatInstallFeedback(upd, false, false);
        CHECK(fb.dialogText.find("Overwrite Mod v2.0.0") != std::string::npos);
        CHECK(fb.dialogText.find("was 1.0.0") != std::string::npos);
        CHECK(fb.canvasMessage.find("loads in a moment") != std::string::npos);
        InstallFeedback off = formatInstallFeedback(upd, false, false, true);
        CHECK(off.canvasMessage.find("stays disabled") != std::string::npos);
        CHECK(off.dialogText.find("stays disabled") != std::string::npos);
        CHECK(off.dialogText.find("loads") == std::string::npos);
        InstallFeedback offZh = formatInstallFeedback(upd, false, true, true);
        CHECK(offZh.dialogText.find("1.0.0") != std::string::npos);
        CHECK(offZh.dialogText.find("stays disabled") == std::string::npos);
        // Stays disabled and still needs a restart (loaded with hooks, or only staged): both are said (review 66-04).
        InstallFeedback offRestart = formatInstallFeedback(upd, true, false, true);
        CHECK(offRestart.dialogText.find("stays disabled") != std::string::npos);
        CHECK(offRestart.dialogText.find("Restart Cubase") != std::string::npos);
        CHECK(offRestart.canvasMessage.find("stays disabled") != std::string::npos &&
              offRestart.canvasMessage.find("Restart Cubase") != std::string::npos);
        InstallZipResult stagedUpd = upd;
        stagedUpd.staged = true;
        CHECK(formatInstallFeedback(stagedUpd, false, false, true).dialogText.find("Restart Cubase") != std::string::npos);
        CHECK(formatInstallFeedback(upd, false, false, true).dialogText.find("Restart Cubase") == std::string::npos);
        CHECK(formatInstallFeedback(upd, true, true, true).dialogText.find("Cubase") != std::string::npos);
        InstallZipResult same = upd;
        same.previousVersion = "2.0.0";
        CHECK(formatInstallFeedback(same, false, false).dialogText.find("was ") == std::string::npos);
    }

    // 9. Localized mod name {"en": ..., "zh": ...} in zip install & overwrite prompt (audit item 18).
    {
        std::wstring zLoc = root + L"\\loc-v1.zip";
        CHECK(writeZip(zLoc, {
            { "loc-mod/mod.json", "{\"id\":\"loc-mod\",\"name\":{\"en\":\"Localized Mod\",\"zh\":\"\xE6\x9C\xAC\xE5\x9C\xB0\xE5\x8C\x96\xE6\xA8\xA1\xE7\xBB\x84\"},\"version\":\"1.0.0\"}" },
        }));
        InstallZipResult r = installZipTo(zLoc, modsRoot);
        CHECK(r.error.empty());
        CHECK(r.name == "Localized Mod");
        CHECK(r.nameZh == "\xE6\x9C\xAC\xE5\x9C\xB0\xE5\x8C\x96\xE6\xA8\xA1\xE7\xBB\x84");
        CHECK(formatInstallFeedback(r, false, false).dialogText.find("Localized Mod v1.0.0") != std::string::npos);
        CHECK(formatInstallFeedback(r, false, true).dialogText.find("\xE6\x9C\xAC\xE5\x9C\xB0\xE5\x8C\x96\xE6\xA8\xA1\xE7\xBB\x84 v1.0.0") != std::string::npos);

        OverwriteInfo seen;
        InstallZipOptions opts;
        opts.confirmOverwrite = [&](const OverwriteInfo& info) { seen = info; return false; };
        InstallZipResult r2 = installZipTo(zLoc, modsRoot, opts);
        CHECK(r2.cancelled);
        CHECK(seen.name == "Localized Mod");
        CHECK(seen.nameZh == "\xE6\x9C\xAC\xE5\x9C\xB0\xE5\x8C\x96\xE6\xA8\xA1\xE7\xBB\x84");
        CHECK(formatOverwritePrompt(seen, false).text.find("Localized Mod") != std::string::npos);
        CHECK(formatOverwritePrompt(seen, true).text.find("\xE6\x9C\xAC\xE5\x9C\xB0\xE5\x8C\x96\xE6\xA8\xA1\xE7\xBB\x84") != std::string::npos);
    }

    // 10. Uninstall: removeModFolder moves the folder to .trash and deletes it there, drops a staged update, leaves a
    // folder with an open file in place (InUse: the caller keeps it for the next start), unlinks junctions unfollowed.
    {
        auto mkMod = [&](const std::string& id) {
            std::wstring d = modsRoot + L"\\" + std::wstring(id.begin(), id.end());
            CreateDirectoryW(d.c_str(), nullptr);
            CreateDirectoryW((d + L"\\sub").c_str(), nullptr);
            std::ofstream(d + L"\\mod.json", std::ios::binary) << "{\"id\":\"" << id << "\"}";
            std::ofstream(d + L"\\sub\\data.bin", std::ios::binary) << "x";
            return d;
        };
        auto trashHas = [&](const std::string& id) {
            WIN32_FIND_DATAW fd;
            std::wstring pat = modsRoot + L"\\.trash\\" + std::wstring(id.begin(), id.end()) + L"-*";
            HANDLE h = FindFirstFileW(pat.c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) return false;
            FindClose(h);
            return true;
        };

        // plain removal
        std::wstring gone = mkMod("gone-mod");
        RemoveOutcome r = removeModFolder(modsRoot, "gone-mod");
        CHECK(r.result == RemoveResult::Removed);
        CHECK(!r.wasMissing && !r.leftover && !r.stagedDropped && r.error.empty());
        CHECK(!pathExists(gone));
        CHECK(!trashHas("gone-mod"));

        // not there: still "removed", nothing else touched
        r = removeModFolder(modsRoot, "gone-mod");
        CHECK(r.result == RemoveResult::Removed && r.wasMissing);

        // a staged update is dropped with it, so the next start does not bring the mod back
        std::wstring staged = mkMod("staged-mod");
        std::wstring stagingRoot = modsRoot + L"\\.staging";
        CreateDirectoryW(stagingRoot.c_str(), nullptr);
        CreateDirectoryW((stagingRoot + L"\\staged-mod").c_str(), nullptr);
        std::ofstream(stagingRoot + L"\\staged-mod\\mod.json", std::ios::binary) << "{\"id\":\"staged-mod\",\"version\":\"2\"}";
        r = removeModFolder(modsRoot, "staged-mod");
        CHECK(r.result == RemoveResult::Removed && r.stagedDropped);
        CHECK(!pathExists(staged) && !pathExists(stagingRoot + L"\\staged-mod"));
        int applied = 0;
        applyStagedInstallsIn(modsRoot, [&](const std::string& id, bool, const std::string&) { applied += id == "staged-mod"; });
        CHECK(applied == 0);
        CHECK(!pathExists(staged));
        // only a staged update left (the folder was removed before): dropped as well
        CreateDirectoryW((stagingRoot + L"\\staged-mod").c_str(), nullptr);
        r = removeModFolder(modsRoot, "staged-mod");
        CHECK(r.result == RemoveResult::Removed && r.wasMissing && r.stagedDropped);
        CHECK(!pathExists(stagingRoot + L"\\staged-mod"));

        // a file in use (opened without delete sharing, as a loaded dependency DLL is): the folder stays where it is
        std::wstring locked = mkMod("locked-mod");
        HANDLE hf = CreateFileW((locked + L"\\sub\\data.bin").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(hf != INVALID_HANDLE_VALUE);
        r = removeModFolder(modsRoot, "locked-mod");
        CHECK(r.result == RemoveResult::InUse);
        CHECK(!r.error.empty());
        CHECK(pathExists(locked + L"\\mod.json") && pathExists(locked + L"\\sub\\data.bin"));
        CHECK(!trashHas("locked-mod"));
        if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf);
        // the next try (the sweep at the next start) gets it
        r = removeModFolder(modsRoot, "locked-mod");
        CHECK(r.result == RemoveResult::Removed && !r.leftover);
        CHECK(!pathExists(locked));

        // a junction inside the mod folder is unlinked; what it points to stays untouched
        std::wstring outside = root + L"\\outside";
        CreateDirectoryW(outside.c_str(), nullptr);
        std::ofstream(outside + L"\\keep.txt", std::ios::binary) << "keep";
        std::wstring linked = mkMod("linked-mod");
        bool junction = createJunction(linked + L"\\link", outside);
        CHECK(junction);
        r = removeModFolder(modsRoot, "linked-mod");
        CHECK(r.result == RemoveResult::Removed && !r.leftover);
        CHECK(!pathExists(linked));
        CHECK(readFile(outside + L"\\keep.txt") == "keep");
        // the mod folder itself a junction (a dev install): unlinked, its target kept
        std::wstring target = root + L"\\dev-build";
        CreateDirectoryW(target.c_str(), nullptr);
        std::ofstream(target + L"\\mod.json", std::ios::binary) << "{\"id\":\"dev-mod\"}";
        CHECK(createJunction(modsRoot + L"\\dev-mod", target));
        r = removeModFolder(modsRoot, "dev-mod");
        CHECK(r.result == RemoveResult::Removed && !r.leftover);
        CHECK(!pathExists(modsRoot + L"\\dev-mod"));
        CHECK(readFile(target + L"\\mod.json") == "{\"id\":\"dev-mod\"}");

        // ids that are not mod ids never reach the file system
        CHECK(removeModFolder(modsRoot, "..").result == RemoveResult::Invalid);
        CHECK(removeModFolder(modsRoot, "cubays").result == RemoveResult::Invalid);
        CHECK(removeModFolder(modsRoot, "").result == RemoveResult::Invalid);
        CHECK(pathExists(modsRoot));

        // a failing move (the injectable mover) is InUse and leaves the folder
        std::wstring stay = mkMod("stay-mod");
        r = removeModFolder(modsRoot, "stay-mod", [](const std::wstring&, const std::wstring&) { return false; });
        CHECK(r.result == RemoveResult::InUse && pathExists(stay + L"\\mod.json"));
    }

    // A mod uninstalled while it runs (hooks) is on "disabled" and on "uninstall"; installing it again (staged, because it is
    // loaded) must keep it and switch it on, not leave it disabled with the uninstall standing.
    CHECK(installKeepsDisabled(true, true, false));       // switched off by the user, replaced: stays off
    CHECK(!installKeepsDisabled(true, true, true));       // uninstalled, installed again: on
    CHECK(!installKeepsDisabled(true, false, false));     // enabled: stays on
    CHECK(!installKeepsDisabled(false, true, false));     // a new install: on
    CHECK(!installKeepsDisabled(false, true, true));
    {
        // the real flow's first half: the zip over a loaded mod is staged and reports a replace, which is where keptDisabled came from
        std::wstring base = root + L"\\reinstall";
        CreateDirectoryW(base.c_str(), nullptr);
        std::wstring mr = base + L"\\Mods";
        CreateDirectoryW(mr.c_str(), nullptr);
        std::wstring hooked = mr + L"\\hooked-mod";
        CreateDirectoryW(hooked.c_str(), nullptr);
        std::ofstream(hooked + L"\\mod.json", std::ios::binary) << "{\"id\":\"hooked-mod\",\"version\":\"1.0.0\"}";
        std::ofstream(hooked + L"\\hooks.dll", std::ios::binary) << "x";
        HANDLE lockH = CreateFileW((hooked + L"\\hooks.dll").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);   // the loaded DLL
        CHECK(lockH != INVALID_HANDLE_VALUE);
        std::wstring z = base + L"\\hooked-mod.zip";
        CHECK(writeZip(z, { { "hooked-mod/mod.json", "{\"id\":\"hooked-mod\",\"version\":\"1.1.0\"}" } }));
        InstallZipOptions o;
        o.isModLoaded = [](const std::string& id) { return id == "hooked-mod"; };
        InstallZipResult r = installZipTo(z, mr, o);
        CHECK(r.error.empty() && r.staged && r.replaced);
        bool pending = true, userDisabled = true;             // what an uninstall of that running mod leaves in mods.json
        CHECK(!installKeepsDisabled(r.replaced, userDisabled, pending));
        InstallFeedback fb = formatInstallFeedback(r, true, false, installKeepsDisabled(r.replaced, userDisabled, pending));
        CHECK(fb.canvasMessage.find("stays disabled") == std::string::npos && fb.canvasMessage.find("Restart Cubase") != std::string::npos);
        if (lockH != INVALID_HANDLE_VALUE) CloseHandle(lockH);
    }

    // Update installs (core 1.0.0): the zip must be the mod that was asked for, and its mod.json "minCubays" is checked
    // before anything is written.
    {
        std::wstring ur = root + L"\\updates";
        CHECK(CreateDirectoryW(ur.c_str(), nullptr) != 0);
        std::wstring um = ur + L"\\mods";
        CHECK(CreateDirectoryW(um.c_str(), nullptr) != 0);
        std::wstring z = ur + L"\\upd-mod.zip";
        CHECK(writeZip(z, {
            { "upd-mod/mod.json", "{\"id\":\"upd-mod\",\"version\":\"1.1.0\",\"minCubays\":\" 1.0.0 \"}" },
            { "upd-mod/payload.txt", "new" },
        }));
        InstallZipOptions o;
        o.expectId = "other-mod";
        InstallZipResult r = installZipTo(z, um, o);
        CHECK(r.error == "this zip is the mod 'upd-mod', not 'other-mod'");
        CHECK(!pathExists(um + L"\\upd-mod") && !pathExists(um + L"\\.staging\\upd-mod"));   // nothing written

        o.expectId = "upd-mod";
        std::string asked;
        o.checkMinCubays = [&](const std::string& need) { asked = need; return std::string("needs Cubays " + need + " or newer (this is 0.20.0)"); };
        r = installZipTo(z, um, o);
        CHECK(asked == "1.0.0");                                        // trimmed
        CHECK(r.error == "needs Cubays 1.0.0 or newer (this is 0.20.0)");
        CHECK(r.minCubays == "1.0.0");
        CHECK(!pathExists(um + L"\\upd-mod") && !pathExists(um + L"\\.staging\\upd-mod"));
        InstallFeedback fb = formatInstallFeedback(r, false, false);
        CHECK(fb.isError && fb.dialogText.find("needs Cubays 1.0.0") != std::string::npos);

        o.checkMinCubays = [&](const std::string&) { return std::string(); };   // this core takes it
        r = installZipTo(z, um, o);
        CHECK(r.error.empty() && r.id == "upd-mod" && r.version == "1.1.0" && r.minCubays == "1.0.0");
        CHECK(readFile(um + L"\\upd-mod\\payload.txt") == "new");

        // A zip without minCubays is not asked about; with the check not set it is not checked at all.
        std::wstring z2 = ur + L"\\plain.zip";
        CHECK(writeZip(z2, { { "plain-mod/mod.json", "{\"id\":\"plain-mod\",\"version\":\"1.0.0\"}" } }));
        int calls = 0;
        InstallZipOptions o2;
        o2.checkMinCubays = [&](const std::string&) { ++calls; return std::string("no"); };
        r = installZipTo(z2, um, o2);
        CHECK(r.error.empty() && calls == 0 && r.minCubays.empty());
        InstallZipResult r2 = installZipTo(z, um);     // no options: minCubays is read, not enforced
        CHECK(r2.error.empty() && r2.minCubays == "1.0.0");
    }

    // The trust question before a .zip installs (core 1.0.0): a mod is executable code. It comes once the zip is known to be a mod
    // (so it can name it), before the overwrite question and before anything is written; Cancel leaves no trace.
    {
        std::wstring tr = root + L"\\trust";
        CHECK(CreateDirectoryW(tr.c_str(), nullptr) != 0);
        std::wstring tm = tr + L"\\mods";                       // never created by an install that was cancelled
        std::wstring z = tr + L"\\trust-mod.zip";
        CHECK(writeZip(z, {
            { "trust-mod/mod.json", "{\"id\":\"trust-mod\",\"name\":{\"en\":\"Trust Mod\",\"zh\":\"\xE4\xBF\xA1\xE4\xBB\xBB\xE6\xA8\xA1\xE7\xBB\x84\"},"
                                    "\"version\":\"1.2.0\",\"author\":\"Some Author\"}" },
            { "trust-mod/payload.txt", "x" },
        }));
        int asked = 0;
        TrustInfo seen;
        InstallZipOptions o;
        o.confirmTrust = [&](const TrustInfo& i) { ++asked; seen = i; return false; };

        // Cancel: the answer is cancelled with no error, and neither the mods folder, a staging folder nor the mod exists.
        InstallZipResult r = installZipTo(z, tm, o);
        CHECK(asked == 1);
        CHECK(seen.id == "trust-mod" && seen.name == "Trust Mod" && seen.version == "1.2.0" && seen.author == "Some Author");
        CHECK(seen.nameZh == "\xE4\xBF\xA1\xE4\xBB\xBB\xE6\xA8\xA1\xE7\xBB\x84");
        CHECK(r.cancelled && r.error.empty() && r.id == "trust-mod" && !r.replaced && !r.staged);
        CHECK(!pathExists(tm));

        // Cancel with the mods folder already there (the usual case): nothing is added to it either.
        CHECK(CreateDirectoryW(tm.c_str(), nullptr) != 0);
        r = installZipTo(z, tm, o);
        CHECK(asked == 2 && r.cancelled && r.error.empty());
        CHECK(!pathExists(tm + L"\\trust-mod") && !pathExists(tm + L"\\.staging"));

        // Confirm: installs as it always did.
        o.confirmTrust = [&](const TrustInfo& i) { ++asked; seen = i; return true; };
        r = installZipTo(z, tm, o);
        CHECK(asked == 3 && !r.cancelled && r.error.empty() && r.id == "trust-mod" && !r.replaced);
        CHECK(readFile(tm + L"\\trust-mod\\payload.txt") == "x");
        CHECK(!pathExists(tm + L"\\.staging\\trust-mod") && !pathExists(tm + L"\\.staging\\.trust-mod.tmp"));

        // Over an installed copy the trust question comes first; a "no" there never reaches the overwrite question, and a
        // "yes" there is followed by it (its own answer still decides).
        std::string order;
        InstallZipOptions both;
        both.confirmTrust = [&](const TrustInfo&) { order += "T"; return false; };
        both.confirmOverwrite = [&](const OverwriteInfo&) { order += "O"; return true; };
        r = installZipTo(z, tm, both);
        CHECK(order == "T" && r.cancelled);
        CHECK(readFile(tm + L"\\trust-mod\\payload.txt") == "x");
        both.confirmTrust = [&](const TrustInfo&) { order += "T"; return true; };
        both.confirmOverwrite = [&](const OverwriteInfo&) { order += "O"; return false; };
        r = installZipTo(z, tm, both);
        CHECK(order == "TTO" && r.cancelled && r.error.empty());
        both.confirmOverwrite = [&](const OverwriteInfo&) { order += "O"; return true; };
        r = installZipTo(z, tm, both);
        CHECK(order == "TTOTO" && !r.cancelled && r.error.empty() && r.replaced);

        // Not set (the update check's installs, programmatic installs): nothing is asked.
        InstallZipOptions none;
        r = installZipTo(z, tm, none);
        CHECK(r.error.empty() && !r.cancelled);

        // A zip that is not a mod never reaches the question: its error comes back as it does without one.
        int calls = 0;
        InstallZipOptions guard;
        guard.confirmTrust = [&](const TrustInfo&) { ++calls; return true; };
        std::wstring zb = tr + L"\\bad.zip";
        CHECK(writeZip(zb, { { "bad-mod/readme.txt", "no manifest" } }));
        r = installZipTo(zb, tm, guard);
        CHECK(r.error == "no bad-mod/mod.json" && !r.cancelled);
        CHECK(writeZip(zb, { { "bad-mod/mod.json", "{broken" } }));
        r = installZipTo(zb, tm, guard);
        CHECK(r.error.rfind("mod.json: ", 0) == 0 && !r.cancelled);
        CHECK(writeZip(zb, { { "bad-mod/mod.json", "{\"id\":\"other-mod\"}" } }));
        r = installZipTo(zb, tm, guard);
        CHECK(r.error == "mod.json id 'other-mod' does not match folder 'bad-mod'" && !r.cancelled);
        CHECK(writeZip(zb, { { "mod.json", "{\"id\":\"bad-mod\"}" } }));
        r = installZipTo(zb, tm, guard);
        CHECK(!r.error.empty() && !r.cancelled);
        CHECK(writeZip(zb, { { "bad-mod/mod.json", "{\"id\":\"bad-mod\"}" } }));
        guard.expectId = "elsewhere";
        r = installZipTo(zb, tm, guard);
        CHECK(r.error == "this zip is the mod 'bad-mod', not 'elsewhere'" && !r.cancelled);
        guard.expectId.clear();
        guard.checkMinCubays = [&](const std::string&) { return std::string("too old"); };
        CHECK(writeZip(zb, { { "bad-mod/mod.json", "{\"id\":\"bad-mod\",\"minCubays\":\"99.0.0\"}" } }));
        r = installZipTo(zb, tm, guard);
        CHECK(r.error == "too old" && !r.cancelled);
        r = installZipTo(tr + L"\\missing.zip", tm, guard);
        CHECK(r.error == "cannot open file" && !r.cancelled);
        CHECK(calls == 0);
        CHECK(!pathExists(tm + L"\\bad-mod") && !pathExists(tm + L"\\.staging\\bad-mod"));

        // What the question says: the mod, its version and author when mod.json gives them; a short English / Chinese text.
        TrustInfo ti;
        ti.id = "trust-mod";
        ti.name = "Trust Mod";
        ti.nameZh = "\xE4\xBF\xA1\xE4\xBB\xBB\xE6\xA8\xA1\xE7\xBB\x84";
        ti.version = "1.2.0";
        ti.author = "Some Author";
        TrustPrompt en = formatTrustPrompt(ti, false);
        CHECK(en.text.find("Install \"Trust Mod\" version 1.2.0 by Some Author?") == 0);
        CHECK(en.text.find("executable code") != std::string::npos && en.text.find("with your rights") != std::string::npos);
        CHECK(en.text.find("only from sources you trust") != std::string::npos);
        CHECK(en.confirmButton == "Install" && en.cancelButton == "Cancel");
        TrustPrompt zhp = formatTrustPrompt(ti, true);
        CHECK(zhp.text.find("\xE8\xA6\x81\xE5\xAE\x89\xE8\xA3\x85\xE2\x80\x9C" "\xE4\xBF\xA1\xE4\xBB\xBB\xE6\xA8\xA1\xE7\xBB\x84\xE2\x80\x9D") == 0);
        CHECK(zhp.text.find("1.2.0") != std::string::npos && zhp.text.find("Some Author") != std::string::npos);
        CHECK(zhp.text.find("\xE5\x8F\xAF\xE6\x89\xA7\xE8\xA1\x8C\xE4\xBB\xA3\xE7\xA0\x81") != std::string::npos);     // 可执行代码
        CHECK(zhp.text.find("\xE4\xBF\xA1\xE4\xBB\xBB\xE7\x9A\x84\xE6\x9D\xA5\xE6\xBA\x90") != std::string::npos);     // 信任的来源
        CHECK(zhp.confirmButton == "\xE5\xAE\x89\xE8\xA3\x85" && zhp.cancelButton == "\xE5\x8F\x96\xE6\xB6\x88");
        CHECK(zhp.text.find("Install") == std::string::npos);
        // No Chinese name: the English one; no name at all: the id; no version / author: left out.
        ti.nameZh.clear();
        CHECK(formatTrustPrompt(ti, true).text.find("Trust Mod") != std::string::npos);
        ti.name.clear();
        ti.version.clear();
        ti.author.clear();
        TrustPrompt bare = formatTrustPrompt(ti, false);
        CHECK(bare.text.find("Install \"trust-mod\"?") == 0);
        CHECK(formatTrustPrompt(ti, true).text.find("trust-mod") != std::string::npos);
        // The manifest's own text cannot change the shape of the warning: control and invisible characters go, it stays short.
        ti.name = "Evil\n\nInstall nothing\r\n  is safe\x01\xE2\x80\xAE\xE2\x80\x8B x";
        ti.author = std::string(500, 'A');
        ti.version = "\xC2\x85" "1.0\t" "beta\x7F";
        TrustPrompt dirty = formatTrustPrompt(ti, false);
        CHECK(dirty.text.find("Install \"Evil Install nothing is safe x\" version 1.0 beta by AAAA") == 0);
        CHECK(dirty.text.find("\xE2\x80\xAE") == std::string::npos && dirty.text.find("\xE2\x80\x8B") == std::string::npos);
        CHECK(dirty.text.find('\r') == std::string::npos && dirty.text.find('\x01') == std::string::npos);
        CHECK(dirty.text.find("\n\n") == dirty.text.find("?\n\n") + 1);                          // only the one break after the question
        CHECK(dirty.text.size() < 400);
        ti.name = std::string(98, 'n') + "\xE4\xBF\xA1\xE4\xBB\xBB";                            // the cap falls inside a character
        TrustPrompt cut = formatTrustPrompt(ti, false);
        CHECK(cut.text.find(std::string(98, 'n') + "\xE2\x80\xA6\"") != std::string::npos);
        CHECK(cut.text.find("\xE4\xBF") == std::string::npos);
        // The fallback box (Cubase's alert cannot be shown): OK / Cancel, Cancel preselected, only OK goes on.
        unsigned fs = trustFallbackBoxStyle();
        CHECK((fs & MB_TYPEMASK) == MB_OKCANCEL && (fs & MB_DEFMASK) == MB_DEFBUTTON2 && (fs & MB_ICONMASK) == MB_ICONWARNING);
        CHECK(trustFallbackAccepted(IDOK));
        CHECK(!trustFallbackAccepted(IDCANCEL));
        CHECK(!trustFallbackAccepted(IDYES));
        CHECK(!trustFallbackAccepted(0));
    }

    // The introduction page (core 1.0.0): Settings > Mods offers Introduction only for what modIntroPage returns, and the core opens
    // exactly that path. The page must lie inside the mod folder (a docs junction or a link that points elsewhere is refused); a mod
    // folder that is itself a junction (a dev install) is fine.
    {
        std::wstring base = root + L"\\intro";
        CreateDirectoryW(base.c_str(), nullptr);
        auto mkPage = [&](const std::wstring& modDir, const char* text) {
            CreateDirectoryW(modDir.c_str(), nullptr);
            CreateDirectoryW((modDir + L"\\docs").c_str(), nullptr);
            std::ofstream(modDir + L"\\docs\\index.html", std::ios::binary) << text;
        };
        auto endsWith = [](const std::wstring& s, const std::wstring& tail) {
            return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
        };
        std::string why;
        // none: no docs folder, an empty one, or a folder named index.html
        std::wstring plain = base + L"\\plain";
        CreateDirectoryW(plain.c_str(), nullptr);
        CHECK(modIntroPage(plain, &why).empty() && !why.empty());
        CreateDirectoryW((plain + L"\\docs").c_str(), nullptr);
        CHECK(modIntroPage(plain).empty());
        CreateDirectoryW((plain + L"\\docs\\index.html").c_str(), nullptr);
        CHECK(modIntroPage(plain, &why).empty() && why.find("not a file") != std::string::npos);
        CHECK(modIntroPage(L"").empty() && modIntroPage(base + L"\\no-such-mod").empty());
        // the page is there: the answer is that file (the path the system opens), also for a folder written with a trailing slash
        std::wstring good = base + L"\\good";
        mkPage(good, "<html>good</html>");
        std::wstring page = modIntroPage(good);
        CHECK(endsWith(page, L"\\good\\docs\\index.html") && readFile(page) == "<html>good</html>");
        CHECK(modIntroPage(good + L"\\") == page);
        // docs is a junction to a folder outside the mod: refused, the file there is not opened
        std::wstring elsewhere = base + L"\\elsewhere";
        CreateDirectoryW(elsewhere.c_str(), nullptr);
        std::ofstream(elsewhere + L"\\index.html", std::ios::binary) << "<html>outside</html>";
        std::wstring escaping = base + L"\\escaping";
        CreateDirectoryW(escaping.c_str(), nullptr);
        CHECK(createJunction(escaping + L"\\docs", elsewhere));
        CHECK(modIntroPage(escaping, &why).empty() && why.find("outside the mod folder") != std::string::npos);
        // docs is a junction to another folder inside the same mod: still inside, accepted
        std::wstring inner = base + L"\\inner";
        CreateDirectoryW(inner.c_str(), nullptr);
        CreateDirectoryW((inner + L"\\pages").c_str(), nullptr);
        std::ofstream(inner + L"\\pages\\index.html", std::ios::binary) << "<html>inner</html>";
        CHECK(createJunction(inner + L"\\docs", inner + L"\\pages"));
        CHECK(endsWith(modIntroPage(inner), L"\\inner\\pages\\index.html"));
        // the mod folder itself a junction (a dev install): the page inside what it points to is accepted, and it is that path
        std::wstring devBuild = base + L"\\dev-build";
        mkPage(devBuild, "<html>dev</html>");
        std::wstring devLink = base + L"\\dev-link";
        CHECK(createJunction(devLink, devBuild));
        CHECK(endsWith(modIntroPage(devLink), L"\\dev-build\\docs\\index.html"));
        // a dev install whose docs points out of the build folder is refused as well
        std::wstring devOut = base + L"\\dev-out";
        CreateDirectoryW(devOut.c_str(), nullptr);
        CHECK(createJunction(devOut + L"\\docs", elsewhere));
        std::wstring devOutLink = base + L"\\dev-out-link";
        CHECK(createJunction(devOutLink, devOut));
        CHECK(modIntroPage(devOutLink).empty());
        // index.html itself a link to a file outside: a file symlink needs a privilege a test may lack, so it only counts when made
        std::wstring linkMod = base + L"\\link-mod";
        CreateDirectoryW(linkMod.c_str(), nullptr);
        CreateDirectoryW((linkMod + L"\\docs").c_str(), nullptr);
        if (CreateSymbolicLinkW((linkMod + L"\\docs\\index.html").c_str(), (elsewhere + L"\\index.html").c_str(),
                                SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE))
            CHECK(modIntroPage(linkMod).empty());
        // a release zip carries the page (docs/ with its media and the empty .nojekyll): an install puts it in the mod folder, and it is offered
        {
            std::wstring z = base + L"\\intro-mod.zip";
            CHECK(writeZip(z, {
                { "intro-mod/mod.json", "{\"id\":\"intro-mod\",\"name\":\"Intro Mod\",\"version\":\"1.0.0\"}" },
                { "intro-mod/docs/.nojekyll", "" },
                { "intro-mod/docs/index.html", "<html>intro</html>" },
                { "intro-mod/docs/media/clip.mp4", "clip" },
            }));
            std::wstring installRoot = base + L"\\mods";
            CreateDirectoryW(installRoot.c_str(), nullptr);
            InstallZipResult r = installZipTo(z, installRoot);
            CHECK(r.error.empty() && r.id == "intro-mod");
            CHECK(readFile(installRoot + L"\\intro-mod\\docs\\media\\clip.mp4") == "clip" && pathExists(installRoot + L"\\intro-mod\\docs\\.nojekyll"));
            CHECK(endsWith(modIntroPage(installRoot + L"\\intro-mod"), L"\\intro-mod\\docs\\index.html"));
        }
        // the file goes: the answer follows at once (the core looks again when Introduction is pressed)
        DeleteFileW((good + L"\\docs\\index.html").c_str());
        CHECK(modIntroPage(good, &why).empty() && why.find("not there") != std::string::npos);
    }

    // A program of the mod keeps running through installs and the uninstall: Windows refuses to overwrite or delete its file
    // but lets it be moved. The new files are all there or the old ones are all there.
    {
        std::wstring base = root + L"\\running";
        CreateDirectoryW(base.c_str(), nullptr);
        std::wstring mods = base + L"\\mods";
        CreateDirectoryW(mods.c_str(), nullptr);
        std::wstring live = mods + L"\\run-mod", exe = live + L"\\helper.exe";
        wchar_t self[MAX_PATH]{};
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        const std::string program = readFile(self);
        auto zipOf = [&](const char* v) {
            std::wstring z = base + L"\\run-" + std::wstring(v, v + strlen(v)) + L".zip";
            CHECK(writeZip(z, {
                { "run-mod/mod.json", std::string("{\"id\":\"run-mod\",\"version\":\"") + v + "\"}" },
                { "run-mod/helper.exe", program + "build-" + v },
                { "run-mod/sub/data.txt", v },
                { std::string("run-mod/only-") + v + ".txt", v },
            }));
            return z;
        };
        const std::wstring z1 = zipOf("1"), z2 = zipOf("2");
        auto allOf = [&](const std::string& v, const std::string& other) {
            return readFile(live + L"\\mod.json").find("\"version\":\"" + v + "\"") != std::string::npos &&
                   readFile(exe) == program + "build-" + v && readFile(live + L"\\sub\\data.txt") == v &&
                   pathExists(live + L"\\only-" + std::wstring(v.begin(), v.end()) + L".txt") &&
                   !pathExists(live + L"\\only-" + std::wstring(other.begin(), other.end()) + L".txt");
        };
        CHECK(installZipTo(z1, mods).error.empty() && allOf("1", "2"));

        // the program's working directory outside and inside the mod folder (inside, Windows refuses to rename the folder)
        for (const std::wstring& workDir : { base, live }) {
            Program p(exe, workDir);
            CHECK(p.running());
            InstallZipResult r = installZipTo(z2, mods);
            CHECK(r.error.empty() && !r.staged && r.replaced && allOf("2", "1"));
            CHECK(p.running());
            { Program next(exe, base); CHECK(next.running()); }          // the client's next start gets the new program
            r = installZipTo(z1, mods);                                  // a downgrade, over the old program still running
            CHECK(r.error.empty() && !r.staged && allOf("1", "2"));
            CHECK(p.running());
            p.stop();
            applyStagedInstallsIn(mods);                                 // the next start
            CHECK(parked(mods, L"run-mod-").empty());
        }

        // a later install also removes what a program kept
        {
            Program p(exe, base);
            CHECK(installZipTo(z2, mods).error.empty());
            CHECK(!parked(mods, L"run-mod-").empty());
            p.stop();
            CHECK(installZipTo(z2, mods).error.empty() && allOf("2", "1"));
            CHECK(parked(mods, L"run-mod-").empty());
        }

        // read-only files
        {
            CHECK(SetFileAttributesW((live + L"\\sub\\data.txt").c_str(), FILE_ATTRIBUTE_READONLY) != 0);
            Program p(exe, live);
            CHECK(installZipTo(z1, mods).error.empty() && allOf("1", "2"));
        }

        // a file that cannot be moved: the old version stays whole; a loaded mod's update waits in .staging for the next start
        {
            Program p(exe, live);
            HANDLE held = CreateFileW((live + L"\\sub\\data.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            CHECK(held != INVALID_HANDLE_VALUE);
            InstallZipResult r = installZipTo(z2, mods);
            CHECK(r.error == "could not replace the existing mod folder" && allOf("1", "2") && p.running());
            InstallZipOptions opts;
            opts.isModLoaded = [](const std::string&) { return true; };
            r = installZipTo(z2, mods, opts);
            CHECK(r.error.empty() && r.staged && allOf("1", "2"));
            CHECK(applyStagedInstallsIn(mods) == 0 && allOf("1", "2"));
            CHECK(pathExists(mods + L"\\.staging\\run-mod\\helper.exe") && pathExists(mods + L"\\.staging\\run-mod\\mod.json"));
            CloseHandle(held);
            CHECK(applyStagedInstallsIn(mods) == 1 && allOf("2", "1") && p.running());
        }

        // the process dies in the middle: no mod.json is left to load a mix, and the old files stay in .trash
        {
            std::wstring staged = mods + L"\\.staging\\run-mod";
            CreateDirectoryW((mods + L"\\.staging").c_str(), nullptr);
            InstallZipOptions opts;
            opts.stageOnly = true;
            CHECK(installZipTo(z1, mods, opts).staged);
            int moves = 0;
            std::string err;
            bool rbFailed = false;
            CHECK(!swapStagedFolder(mods, staged, live, &err, &rbFailed,
                                    [&](const std::wstring& a, const std::wstring& b) {
                                        // the folder rename is refused; the new mod.json is set aside, 4 old files go out,
                                        // 1 new one comes in, and nothing moves after that
                                        ++moves;
                                        return moves > 1 && moves <= 7 && moveDirRetrying(a, b);
                                    }));
            CHECK(rbFailed && err.find(".trash") != std::string::npos);
            CHECK(!pathExists(live + L"\\mod.json"));
            applyStagedInstallsIn(mods);                                 // the sweep keeps the only copy of the old mod.json
            bool kept = false;
            for (const std::wstring& d : parked(mods, L"run-mod-"))
                kept = kept || readFile(d + L"\\mod.json").find("\"version\":\"2\"") != std::string::npos;
            CHECK(kept);
            CHECK(installZipTo(z2, mods).error.empty() && allOf("2", "1"));
            CHECK(parked(mods, L"run-mod-").empty());
        }

        // a mod without a program: a folder that cannot be renamed is refused as before, no file is touched one by one
        {
            std::wstring plain = mods + L"\\plain-mod", staged = mods + L"\\.staging\\plain-mod";
            CreateDirectoryW(plain.c_str(), nullptr);
            CreateDirectoryW((mods + L"\\.staging").c_str(), nullptr);
            CreateDirectoryW(staged.c_str(), nullptr);
            std::ofstream(plain + L"\\mod.json") << "{\"id\":\"plain-mod\"}";
            std::ofstream(staged + L"\\mod.json") << "{\"id\":\"plain-mod\"}";
            int moves = 0;
            CHECK(!swapStagedFolder(mods, staged, plain, nullptr, nullptr,
                                    [&](const std::wstring&, const std::wstring&) { ++moves; return false; }));
            CHECK(moves == 1 && pathExists(plain + L"\\mod.json") && pathExists(staged + L"\\mod.json"));
            cleanDir(staged);
            cleanDir(plain);
        }

        // uninstall while the program runs: the mod is gone at once, the program goes on, its file goes later
        {
            Program p(exe, base);
            RemoveOutcome r = removeModFolder(mods, "run-mod");
            CHECK(r.result == RemoveResult::Removed && r.leftover && !pathExists(live) && p.running());
            applyStagedInstallsIn(mods);
            CHECK(!parked(mods, L"run-mod-").empty());
            p.stop();
            applyStagedInstallsIn(mods);
            CHECK(parked(mods, L"run-mod-").empty());
        }
    }

    cleanDir(root);
    printf("manager selftest: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
