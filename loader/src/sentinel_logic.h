#pragma once
#include <windows.h>
#include <string>
#include <vector>

// The record files of the crash sentinel (safestart.h): session.dat, or session.<pid>.dat while another process holds
// that one (an older Cubase that hung while closing keeps it for hours). Win32 files only, no Cubase:
// loader/selftest/sentinel_selftest.cpp.
namespace cucu::sentinel {

// The record: written in place through the mapping, read back with ReadFile at the next start.
struct Sentinel {
    char magic[8];                     // "CUBAYSS1"
    DWORD pid;
    DWORD uncleanBefore;               // unclean exits in a row without a mod frame, before this session
    ULONGLONG started;                 // FILETIME (UTC)
    char owner[64];                    // the mod id of the outermost mod frame on the UI thread now, "" none
};
inline constexpr char kMagic[8] = { 'C', 'U', 'B', 'A', 'Y', 'S', 'S', '1' };

struct Record {
    std::wstring path;
    Sentinel s{};
    bool valid = false;                // whole and with the magic
};

// Is the process that wrote a record still running? (safestart.cpp asks Windows.)
using Alive = bool (*)(DWORD pid, ULONGLONG started);

// Every record in dir that can be read. One that cannot is in somebody's hands and stays out.
std::vector<Record> readAll(const std::wstring& dir);
bool running(const Record& r, Alive alive);
// The records of processes that are gone, the newest first: that one is "the last session".
std::vector<Record> gone(const std::vector<Record>& records, Alive alive);
// Deletes a judged record, unless another session has written its own under that name meanwhile.
void remove(const Record& r);
// This session's file, opened for writing: session.dat, else session.<pid>.dat. INVALID_HANDLE_VALUE: neither
// (GetLastError); path is the file tried last.
HANDLE create(const std::wstring& dir, DWORD pid, std::wstring& path);
std::wstring fileName(const std::wstring& path);

} // namespace cucu::sentinel
