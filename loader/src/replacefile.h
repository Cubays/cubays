#pragma once
// Swaps a freshly written file over the one it replaces (settingsfile.cpp, coreprefs.cpp, keycmd.cpp, mods.cpp, tabhost.cpp,
// projectdata_logic.cpp, snapshot.cpp, childview.cpp). Header only.
#include <windows.h>
#include <string>

namespace cucu {

// How long replaceFile keeps trying. Windows refuses the swap for a moment when the file was just written or swapped (saves
// that follow each other at once, a scanner looking at the file): nearly always for less than this. On a fully loaded machine
// the refusals can last for seconds; callers can be on the UI thread, so such a save still fails.
inline constexpr unsigned kReplaceRetryMs = 200;

// MoveFileExW(tmp, path, replace + write through), tried again within kReplaceRetryMs while it is refused as in use. A target
// that is read-only or a folder stays refused, so that one fails at once. False: both files as they were; GetLastError() is the
// last refusal.
inline bool replaceFile(const std::wstring& tmp, const std::wstring& path)
{
    const ULONGLONG start = GetTickCount64();
    for (DWORD wait = 1;; wait = wait < 16 ? wait * 2 : 16) {
        if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
        const DWORD e = GetLastError();
        const bool busy = e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION;
        const DWORD a = GetFileAttributesW(path.c_str());
        const bool fixed = a != INVALID_FILE_ATTRIBUTES && (a & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY));
        if (!busy || fixed || GetTickCount64() - start >= kReplaceRetryMs) {
            SetLastError(e);
            return false;
        }
        Sleep(wait);
    }
}

} // namespace cucu
