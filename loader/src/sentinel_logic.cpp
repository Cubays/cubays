// Record files of the crash sentinel (see sentinel_logic.h).
#include <algorithm>
#include <cstring>
#include <cwchar>
#include "sentinel_logic.h"

namespace cucu::sentinel {

namespace {

// session.dat or session.<digits>.dat: nothing else in the folder is ever read or removed.
bool recordName(const wchar_t* name)
{
    if (!_wcsicmp(name, L"session.dat")) return true;
    size_t n = wcslen(name);
    if (n <= 12 || _wcsnicmp(name, L"session.", 8) || _wcsicmp(name + n - 4, L".dat")) return false;
    for (size_t i = 8; i < n - 4; ++i)
        if (name[i] < L'0' || name[i] > L'9') return false;
    return true;
}

bool read(const std::wstring& path, Record& r)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD got = 0;
    r.path = path;
    memset(&r.s, 0, sizeof r.s);
    r.valid = ReadFile(f, &r.s, sizeof r.s, &got, nullptr) && got == sizeof r.s &&
              !memcmp(r.s.magic, kMagic, sizeof kMagic);
    CloseHandle(f);
    r.s.owner[sizeof r.s.owner - 1] = 0;
    return true;
}

} // namespace

std::vector<Record> readAll(const std::wstring& dir)
{
    std::vector<Record> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\session*.dat").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        Record r;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && recordName(fd.cFileName) &&
            read(dir + L"\\" + fd.cFileName, r))
            out.push_back(r);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

bool running(const Record& r, Alive alive) { return r.valid && alive(r.s.pid, r.s.started); }

std::vector<Record> gone(const std::vector<Record>& records, Alive alive)
{
    std::vector<Record> out;
    for (const Record& r : records)
        if (!running(r, alive)) out.push_back(r);
    auto age = [](const Record& r) { return r.valid ? r.s.started : 0; };   // a torn record only counts when alone
    std::stable_sort(out.begin(), out.end(), [&](const Record& a, const Record& b) { return age(a) > age(b); });
    return out;
}

void remove(const Record& r)
{
    Record now;
    if (read(r.path, now) && now.valid == r.valid && !memcmp(&now.s, &r.s, sizeof r.s)) DeleteFileW(r.path.c_str());
}

HANDLE create(const std::wstring& dir, DWORD pid, std::wstring& path)
{
    HANDLE f = INVALID_HANDLE_VALUE;
    for (int own = 0; own < 2 && f == INVALID_HANDLE_VALUE; ++own) {
        path = dir + (own ? L"\\session." + std::to_wstring(pid) + L".dat" : L"\\session.dat");
        // Rework R11: share read+delete so an overlapping cleanup or relaunch never hits a sharing violation.
        f = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    return f;
}

std::wstring fileName(const std::wstring& path) { return path.substr(path.find_last_of(L"\\/") + 1); }

} // namespace cucu::sentinel
