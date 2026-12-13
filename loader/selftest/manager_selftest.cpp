// Offline selftest for mod-.zip validation, backslash separator normalization (#21),
// streaming extraction / size cap (#65), staged swap + applyStagedInstalls (#37),
// and Settings -> Mods install feedback formatting (#20).
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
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

} // namespace

int main()
{
    using namespace cucu::manager;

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
            CHECK(!pathExists(modsRoot + L"\\.staging\\demo-mod"));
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
            CHECK(pathExists(modsRoot + L"\\.staging\\demo-mod\\new.txt"));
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
                                       return MoveFileExW(a.c_str(), b.c_str(), 0) != 0;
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
                                      return MoveFileExW(a.c_str(), b.c_str(), 0) != 0;
                                  }
                                  return false;   // both staged->live and rollback old->live fail
                              });
        CHECK(!ok);
        CHECK(rbFailed);
        CHECK(err.find("rollback failed") != std::string::npos);
        CHECK(err.find(".trash\\rb-mod-") != std::string::npos);
        CHECK(!trashedPath.empty() && readFile(trashedPath + L"\\orig.txt") == "orig");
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

    cleanDir(root);
    printf("manager selftest: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
