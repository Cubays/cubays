#pragma once
// Where a file goes that Cubase has rendered into a folder of our own. No Cubase; exercised by loader/selftest/service_song_selftest.cpp.
#include <windows.h>
#include <filesystem>
#include <system_error>

namespace cucu::service::song {

// 0: done, otherwise the error of Windows, and the file is where it was. Never over another file: without the flag for it, the move
// fails when one is there by now.
inline DWORD moveRender(const std::filesystem::path& made, const std::filesystem::path& target)
{
    return MoveFileExW(made.c_str(), target.c_str(), MOVEFILE_COPY_ALLOWED) ? 0 : GetLastError();
}

// A render that could not be moved stays in the folder, for the answer says that it is there. Anything else goes with it.
inline void dropFolder(const std::filesystem::path& folder, const std::filesystem::path& made)
{
    std::error_code ec;
    if (made.empty() || !std::filesystem::exists(made, ec)) std::filesystem::remove_all(folder, ec);
}

} // namespace cucu::service::song
