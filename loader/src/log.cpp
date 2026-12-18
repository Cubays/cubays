#include <windows.h>
#include <shlobj.h>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include "log.h"

namespace cucu {

namespace {

constexpr size_t kDefaultMaxLogBytes = 10u * 1024u * 1024u;

std::mutex g_mx;
FILE* g_file = nullptr;
std::wstring g_dataDir;
std::wstring g_logPath;
std::wstring g_prevPath;
size_t g_maxBytes = kDefaultMaxLogBytes;
size_t g_bytesWritten = 0;
std::atomic<int> g_minLevel{ (int)Level::Info };
bool g_envLevelSet = false;

void cleanStalePidLogsLocked(const std::wstring& dir)
{
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\cubays.*.log").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (_wcsicmp(fd.cFileName, L"cubays.prev.log") == 0) continue;
        // Files held open by another running Cubase instance (_SH_DENYWR) cannot be deleted and stay untouched.
        DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void rotateLocked()
{
    if (!g_file) return;
    fflush(g_file);
    fclose(g_file);
    g_file = nullptr;
    if (!g_prevPath.empty())
        MoveFileExW(g_logPath.c_str(), g_prevPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = _wfsopen(g_logPath.c_str(), L"w", _SH_DENYWR);
    g_bytesWritten = 0;
}

} // namespace

std::string narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring widen(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

bool diagEnabled()
{
    static const bool on = [] {
        wchar_t buf[8]{};
        DWORD n = GetEnvironmentVariableW(L"CUBAYS_DIAG", buf, _countof(buf));
        return n == 1 && buf[0] == L'1';
    }();
    return on;
}

bool parseLogLevel(const char* s, Level& out)
{
    if (!s || !*s) return false;
    std::string k;
    for (const char* p = s; *p; ++p) {
        if (!std::isspace((unsigned char)*p)) k.push_back((char)std::tolower((unsigned char)*p));
    }
    if (k == "debug" || k == "dbg") { out = Level::Debug; return true; }
    if (k == "info"  || k == "inf") { out = Level::Info;  return true; }
    if (k == "warn"  || k == "warning" || k == "wrn") { out = Level::Warn;  return true; }
    if (k == "error" || k == "err") { out = Level::Error; return true; }
    return false;
}

void logSetMinLevel(Level lvl)
{
    g_minLevel.store((int)lvl, std::memory_order_relaxed);
}

void logApplyConfigLevel(const char* levelName)
{
    Level parsed = Level::Info;
    if (!parseLogLevel(levelName, parsed)) return;
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_envLevelSet) g_minLevel.store((int)parsed, std::memory_order_relaxed);
}

Level logMinLevel()
{
    return (Level)g_minLevel.load(std::memory_order_relaxed);
}

void logSetMaxBytes(size_t maxBytes)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_maxBytes = maxBytes ? maxBytes : kDefaultMaxLogBytes;
}

void setDataDir(const std::wstring& dir)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_dataDir = dir;
}

std::wstring dataDir()
{
    if (!g_dataDir.empty()) {
        CreateDirectoryW(g_dataDir.c_str(), nullptr);
        return g_dataDir;
    }
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p))) {
        r = std::wstring(p) + L"\\Cubays";
        CoTaskMemFree(p);
    }
    CreateDirectoryW(r.c_str(), nullptr);
    return r;
}

std::wstring modsDir()
{
    std::wstring d = dataDir() + L"\\mods";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

std::wstring logPath()
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_logPath.empty()) return g_logPath;
    return dataDir() + L"\\cubays.log";
}

void logInit()
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_file) return;
    g_minLevel.store((int)(diagEnabled() ? Level::Debug : Level::Info), std::memory_order_relaxed);
    g_envLevelSet = false;
    {
        char envBuf[32]{};
        DWORD n = GetEnvironmentVariableA("CUBAYS_LOG_LEVEL", envBuf, (DWORD)sizeof envBuf);
        Level envLvl = Level::Info;
        if (n > 0 && n < sizeof envBuf && parseLogLevel(envBuf, envLvl)) {
            g_minLevel.store((int)envLvl, std::memory_order_relaxed);
            g_envLevelSet = true;
        }
    }
    std::wstring dir = dataDir();
    cleanStalePidLogsLocked(dir);
    std::wstring path = dir + L"\\cubays.log";
    std::wstring prev = dir + L"\\cubays.prev.log";
    MoveFileExW(path.c_str(), prev.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = _wfsopen(path.c_str(), L"w", _SH_DENYWR);
    if (g_file) {
        g_logPath = path;
        g_prevPath = prev;
    } else {   // another Cubase instance holds cubays.log
        std::wstring pid = std::to_wstring(GetCurrentProcessId());
        g_logPath = dir + L"\\cubays." + pid + L".log";
        g_prevPath = dir + L"\\cubays." + pid + L".prev.log";
        g_file = _wfsopen(g_logPath.c_str(), L"w", _SH_DENYWR);
    }
    g_bytesWritten = 0;
}

void logFlush()
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_file) return;
    fflush(g_file);
}

void logShutdown()
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_file) {
        fflush(g_file);
        fclose(g_file);
        g_file = nullptr;
    }
    g_bytesWritten = 0;
}

void logWriteV(Level lvl, const char* tag, const char* fmt, va_list ap)
{
    static const char* L[] = { "DBG", "INF", "WRN", "ERR" };
    if ((int)lvl < 0 || (int)lvl > 3) lvl = Level::Info;
    if ((int)lvl < g_minLevel.load(std::memory_order_relaxed)) return;
    char msg[2048];
    vsnprintf(msg, sizeof msg, fmt, ap);
    SYSTEMTIME t; GetLocalTime(&t);
    char line[2300];
    int n = snprintf(line, sizeof line, "%02d:%02d:%02d.%03d [%s] %-12s %s\n",
                     t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, L[(int)lvl], tag, msg);
    if (n < 0) return;
    size_t len = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;
    OutputDebugStringA(line);
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_file) return;
    if (g_maxBytes > 0 && g_bytesWritten > 0 && g_bytesWritten + len > g_maxBytes) {
        rotateLocked();
        if (!g_file) return;
    }
    fputs(line, g_file);
    g_bytesWritten += len;
    if (lvl >= Level::Info) fflush(g_file);
}

void logWrite(Level lvl, const char* tag, const char* fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    logWriteV(lvl, tag, fmt, ap);
    va_end(ap);
}

} // namespace cucu
