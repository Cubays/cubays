#include <windows.h>
#include <shlobj.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include "log.h"

namespace cucu {

static std::mutex g_mx;
static FILE* g_file = nullptr;
static std::wstring g_dataDir;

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

void setDataDir(const std::wstring& dir)
{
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

void logInit()
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_file) return;
    std::wstring path = dataDir() + L"\\cubays.log";
    std::wstring prev = dataDir() + L"\\cubays.prev.log";
    MoveFileExW(path.c_str(), prev.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_file = _wfsopen(path.c_str(), L"w", _SH_DENYWR);
    if (!g_file) {   // another Cubase instance holds cubays.log
        std::wstring own = dataDir() + L"\\cubays." + std::to_wstring(GetCurrentProcessId()) + L".log";
        g_file = _wfsopen(own.c_str(), L"w", _SH_DENYWR);
    }
}

void logShutdown()
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_file) { fclose(g_file); g_file = nullptr; }
}

void logWriteV(Level lvl, const char* tag, const char* fmt, va_list ap)
{
    static const char* L[] = { "DBG", "INF", "WRN", "ERR" };
    if ((int)lvl < 0 || (int)lvl > 3) lvl = Level::Info;
    char msg[2048];
    vsnprintf(msg, sizeof msg, fmt, ap);
    SYSTEMTIME t; GetLocalTime(&t);
    char line[2300];
    snprintf(line, sizeof line, "%02d:%02d:%02d.%03d [%s] %-12s %s\n",
             t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, L[(int)lvl], tag, msg);
    OutputDebugStringA(line);
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_file) { fputs(line, g_file); fflush(g_file); }
}

void logWrite(Level lvl, const char* tag, const char* fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    logWriteV(lvl, tag, fmt, ap);
    va_end(ap);
}

} // namespace cucu
