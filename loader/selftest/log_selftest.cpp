#include <windows.h>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include "log.h"

namespace {

int g_checks = 0;
int g_failed = 0;

void check(bool ok, const char* expr, int line)
{
    ++g_checks;
    if (!ok) {
        ++g_failed;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

std::string readText(const std::wstring& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool fileExists(const std::wstring& p)
{
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

void removeTree(const std::wstring& dir)
{
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            std::wstring p = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) removeTree(p);
            else DeleteFileW(p.c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

} // namespace

int main()
{
    using namespace cucu;

    // 1. Level parsing.
    {
        Level lv = Level::Error;
        CHECK(parseLogLevel("debug", lv) && lv == Level::Debug);
        CHECK(parseLogLevel("DBG", lv) && lv == Level::Debug);
        CHECK(parseLogLevel(" Info ", lv) && lv == Level::Info);
        CHECK(parseLogLevel("WARNING", lv) && lv == Level::Warn);
        CHECK(parseLogLevel("err", lv) && lv == Level::Error);
        CHECK(!parseLogLevel("verbose", lv));
        CHECK(!parseLogLevel("", lv));
        CHECK(!parseLogLevel(nullptr, lv));
    }

    // Create isolated temp directory.
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = std::wstring(tmp) + L"cubays-log-selftest-" + std::to_wstring(GetCurrentProcessId());
    removeTree(dir);
    CreateDirectoryW(dir.c_str(), nullptr);
    SetEnvironmentVariableW(L"CUBAYS_LOG_LEVEL", nullptr);
    setDataDir(dir);

    // 2. Stale PID log cleanup on logInit() while preserving cubays.prev.log.
    {
        { std::ofstream f(dir + L"\\cubays.99999.log"); f << "stale"; }
        { std::ofstream f(dir + L"\\cubays.99999.prev.log"); f << "stale prev"; }
        { std::ofstream f(dir + L"\\cubays.log"); f << "old main"; }
        CHECK(fileExists(dir + L"\\cubays.99999.log"));
        CHECK(fileExists(dir + L"\\cubays.99999.prev.log"));

        logInit();
        CHECK(!fileExists(dir + L"\\cubays.99999.log"));
        CHECK(!fileExists(dir + L"\\cubays.99999.prev.log"));
        CHECK(fileExists(dir + L"\\cubays.prev.log"));
        CHECK(readText(dir + L"\\cubays.prev.log") == "old main");
        CHECK(logPath() == dir + L"\\cubays.log");
    }

    // 3. Minimum level filtering and per-line flush for Info/Warn/Error (Debug may stay buffered).
    {
        logSetMinLevel(Level::Info);
        CHECK(logMinLevel() == Level::Info);
        CU_LOGD("hidden debug line");
        CU_LOGI("visible info line");
        // Info flushes immediately without explicit logFlush().
        std::string cur = readText(logPath());
        CHECK(cur.find("hidden debug line") == std::string::npos);
        CHECK(cur.find("visible info line") != std::string::npos);

        logApplyConfigLevel("debug");
        CHECK(logMinLevel() == Level::Debug);
        CU_LOGD("now visible debug line");
        logFlush();
        cur = readText(logPath());
        CHECK(cur.find("now visible debug line") != std::string::npos);

        logSetMinLevel(Level::Warn);
        CU_LOGI("filtered info line");
        CU_LOGW("visible warn line");
        // Warn flushes immediately without explicit logFlush().
        cur = readText(logPath());
        CHECK(cur.find("filtered info line") == std::string::npos);
        CHECK(cur.find("visible warn line") != std::string::npos);
    }

    // 4. Size cap with in-session rotation (audit item 40).
    {
        logShutdown();
        logSetMaxBytes(400);
        logInit();
        logSetMinLevel(Level::Info);
        for (int i = 0; i < 12; ++i) {
            CU_LOGI("rotation-line-%02d: xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx", i);
        }
        std::string cur = readText(dir + L"\\cubays.log");
        std::string prev = readText(dir + L"\\cubays.prev.log");
        CHECK(!cur.empty());
        CHECK(!prev.empty());
        CHECK(cur.size() <= 400);
        CHECK(cur.find("rotation-line-11") != std::string::npos);
        CHECK(cur.find("rotation-line-00") == std::string::npos);
        CHECK(prev.find("rotation-line-") != std::string::npos);
        logShutdown();
    }

    // 5. Fallback PID log path when cubays.log is held locked by another instance.
    {
        HANDLE hold = CreateFileW((dir + L"\\cubays.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(hold != INVALID_HANDLE_VALUE);
        logSetMaxBytes(0);
        logInit();
        std::wstring expected = dir + L"\\cubays." + std::to_wstring(GetCurrentProcessId()) + L".log";
        CHECK(logPath() == expected);
        CU_LOGW("second instance line");
        CHECK(readText(expected).find("second instance line") != std::string::npos);
        logShutdown();
        CloseHandle(hold);
    }

    removeTree(dir);
    printf("log selftest: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
