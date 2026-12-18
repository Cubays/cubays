#pragma once
#include <cstdarg>
#include <string>

namespace cucu {

enum class Level { Debug = 0, Info = 1, Warn = 2, Error = 3 };

void logInit();
void logShutdown();
void logFlush();
void logWrite(Level lvl, const char* tag, const char* fmt, ...);
void logWriteV(Level lvl, const char* tag, const char* fmt, va_list ap);
void logSetMinLevel(Level lvl);
void logApplyConfigLevel(const char* levelName);   // from style.json; ignored if CUBAYS_LOG_LEVEL env is set
Level logMinLevel();
bool parseLogLevel(const char* s, Level& out);
void logSetMaxBytes(size_t maxBytes);              // 0 = default (10 MB); for tests / tuning
std::wstring logPath();                            // actual log file path opened by logInit()

// Developer diagnostics (per-input logging, page tracing): on only when CUBAYS_DIAG is exactly "1". Read once.
bool         diagEnabled();

std::wstring dataDir();   // %APPDATA%\Cubays
void         setDataDir(const std::wstring& dir);   // preview override; empty = %APPDATA%\Cubays
std::wstring modsDir();   // %APPDATA%\Cubays\mods
std::string  narrow(const std::wstring& w);
std::wstring widen(const std::string& s);

} // namespace cucu

#define CU_LOGD(...) ::cucu::logWrite(::cucu::Level::Debug, "loader", __VA_ARGS__)
#define CU_LOGI(...) ::cucu::logWrite(::cucu::Level::Info,  "loader", __VA_ARGS__)
#define CU_LOGW(...) ::cucu::logWrite(::cucu::Level::Warn,  "loader", __VA_ARGS__)
#define CU_LOGE(...) ::cucu::logWrite(::cucu::Level::Error, "loader", __VA_ARGS__)
