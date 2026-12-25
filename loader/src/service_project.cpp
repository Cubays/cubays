// Core service "cubays.exp.project" v1 (sdk/include/cubays/service_project.h): which project is active, its file and whether a
// mod's preview still belongs to it. The model (activation), projectkey.cpp (key), cubase.cpp (name) and projectdata.cpp
// (path, Cubase's writes) know Cubase; this part adds the file proof, from file metadata only. activeFile() there may bring
// the per-project id files up to date, as its ticker does.
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <cubays/service_project.h>
#include "cubase.h"
#include "model.h"
#include "projectdata.h"
#include "projectdata_logic.h"
#include "projectkey.h"
#include "runtime.h"
#include "service_logic.h"
#include "service_project_logic.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service {

namespace {

// What a snapshot stands for. Equal fields = the same project, unsaved since, in the same untouched file.
struct Binding {
    uint64_t activation = 0, writes = 0, revision = 0;
    std::wstring path;
    FILE_ID_INFO file{};
    LONGLONG written = 0;           // last write time: also a write that reached the file through another name of it
    LONGLONG changed = 0;           // change time: also a write that put the last write time back
};
std::map<std::string, Binding> g_bindings;   // at most one per live mod
uint64_t g_nextRevision = 1;
bool g_stopping = false;

bool sameFile(const FILE_ID_INFO& a, const FILE_ID_INFO& b)
{
    return a.VolumeSerialNumber == b.VolumeSerialNumber && !std::memcmp(&a.FileId, &b.FileId, sizeof a.FileId);
}

// ------------------------------------------------------------------------------------------- the active project, no proof
int activeNow(uint64_t& number)
{
    if (g_stopping || !cb::projectFileAvailable()) return CU_PROJECT_UNAVAILABLE;
    void* root = cb::activeRoot();
    if (!root) return CU_PROJECT_NO_PROJECT;
    number = model::projectActivation(root);
    return number ? CU_PROJECT_OK : CU_PROJECT_BUSY;        // 0: the model has not announced this project yet
}

int activePath(uint64_t& number, std::wstring& path)
{
    const int rc = activeNow(number);
    if (rc != CU_PROJECT_OK) return rc;
    if (projectdata::saving()) return CU_PROJECT_BUSY;      // Cubase may have the project's path in transit
    switch (projectdata::activeFile(path)) {
    case projectdata::FileState::Saved:   return CU_PROJECT_OK;
    case projectdata::FileState::Unsaved: return CU_PROJECT_UNSAVED;
    default:                              return CU_PROJECT_UNAVAILABLE;
    }
}

// --------------------------------------------------------------------------------------------------------- the file proof
// Accepts ordinary absolute drive paths only: a mod's input is never resolved against the process directory.
bool localPath(std::wstring& path)
{
    std::replace(path.begin(), path.end(), L'/', L'\\');
    if (path.size() < 4 || path.size() >= 32767 || path[1] != L':' || path[2] != L'\\' ||
        !((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        path.find_first_of(L":*?\"<>|", 2) != path.npos || !pdata::isProjectFile(path)) return false;
    for (size_t pos = 3; pos < path.size();) {
        size_t end = path.find(L'\\', pos);
        if (end == path.npos) end = path.size();
        if (end == pos || path[end - 1] == L'.' || path[end - 1] == L' ') return false;
        pos = end + 1;
    }
    return path.back() != L'\\';
}

int identify(const std::wstring& path, FILE_ID_INFO& id, LONGLONG& written, LONGLONG& changed)
{
    const UINT drive = GetDriveTypeW(path.substr(0, 3).c_str());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE) return CU_PROJECT_UNAVAILABLE;
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND ? CU_PROJECT_FILE_GONE : CU_PROJECT_UNAVAILABLE;
    }
    struct Close { HANDLE h; ~Close() { CloseHandle(h); } } close{ h };
    FILE_ATTRIBUTE_TAG_INFO attr{};
    FILE_BASIC_INFO basic{};
    FILE_STANDARD_INFO info{};
    if (GetFileType(h) != FILE_TYPE_DISK ||
        !GetFileInformationByHandleEx(h, FileAttributeTagInfo, &attr, sizeof attr) ||
        (attr.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)) ||
        !GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof basic) ||
        !GetFileInformationByHandleEx(h, FileStandardInfo, &info, sizeof info) ||
        info.DeletePending || info.NumberOfLinks != 1 ||
        !GetFileInformationByHandleEx(h, FileIdInfo, &id, sizeof id)) return CU_PROJECT_UNAVAILABLE;
    const FILE_ID_128 empty{};
    if (!std::memcmp(&id.FileId, &empty, sizeof empty)) return CU_PROJECT_UNAVAILABLE;
    written = basic.LastWriteTime.QuadPart;
    changed = basic.ChangeTime.QuadPart;

    // The name Windows resolves the file to must be the path itself: no junction, no short name.
    std::wstring finalName(path.size() + 5, L'\0');
    const DWORD n = GetFinalPathNameByHandleW(h, finalName.data(), static_cast<DWORD>(finalName.size()), 0);
    if (n != path.size() + 4 || finalName.compare(0, 4, L"\\\\?\\") != 0 ||
        !pdata::sameName(path, std::wstring_view(finalName.data() + 4, n - 4))) return CU_PROJECT_UNAVAILABLE;
    return CU_PROJECT_OK;
}

int observe(Binding& b)
{
    const bool watched = projectdata::fileWrites(b.writes);   // before the file is looked at
    int rc = activePath(b.activation, b.path);
    if (rc != CU_PROJECT_OK) return rc;
    if (!watched || !localPath(b.path)) return CU_PROJECT_UNAVAILABLE;
    rc = identify(b.path, b.file, b.written, b.changed);
    if (rc != CU_PROJECT_OK) return rc;
    uint64_t writes = 0;
    return projectdata::fileWrites(writes) && writes == b.writes ? CU_PROJECT_OK : CU_PROJECT_BUSY;
}

// The active project's file as it is now, in `b`, compared with what `mod` holds: b.revision is the held snapshot's, or 0.
// Whatever cannot be confirmed ends the held one, even when a later look finds the same file again. A save is only waited
// for: whether it touched the file shows in the write count afterwards.
int compareHeld(const std::string& mod, Binding& b)
{
    if (projectdata::saving()) return CU_PROJECT_BUSY;
    auto it = g_bindings.find(mod);
    const int rc = observe(b);
    if (it == g_bindings.end()) return rc;
    const Binding& held = it->second;
    if (rc == CU_PROJECT_OK && held.activation == b.activation && held.writes == b.writes && held.path == b.path &&
        held.written == b.written && held.changed == b.changed && sameFile(held.file, b.file)) b.revision = held.revision;
    else g_bindings.erase(it);
    return rc;
}

// ----------------------------------------------------------------------------------------------------------------- table
// Hands out a text by the rule of activeFile and name.
int giveText(const std::wstring& text, char* out, uint32_t cap, uint32_t* required)
{
    const std::string bytes = pdata::utf8(text);
    if (bytes.empty() || pdata::wide(bytes) != text) return CU_PROJECT_UNAVAILABLE;     // a name that has no UTF-8 form
    *required = static_cast<uint32_t>(bytes.size() + 1);
    if (cap < *required) return CU_PROJECT_SHORT;
    std::memcpy(out, bytes.c_str(), *required);
    return CU_PROJECT_OK;
}

int activation(uint64_t* out)
{
    if (!onUiThread()) return CU_PROJECT_THREAD;
    if (!out) return CU_PROJECT_BAD_ARG;
    uint64_t number = 0;
    const int rc = activeNow(number);
    if (rc == CU_PROJECT_OK) *out = number;
    return rc;
}

int activeFile(char* utf8, uint32_t cap, uint32_t* required)
{
    if (!onUiThread()) return CU_PROJECT_THREAD;
    if (!required || (!utf8 && cap)) return CU_PROJECT_BAD_ARG;
    uint64_t number = 0;
    std::wstring path;
    const int rc = activePath(number, path);
    return rc == CU_PROJECT_OK ? giveText(path, utf8, cap, required) : rc;
}

int snapshot(const CuHost* self, CuProjectSnapshot* out)
{
    if (!onUiThread()) return CU_PROJECT_THREAD;
    std::string mod;
    if (!self || !abi::sizeOk(out, project::kSnapshotV1) || !liveHostId(self, mod)) return CU_PROJECT_BAD_ARG;
    Binding b;
    const int rc = compareHeld(mod, b);
    if (rc != CU_PROJECT_OK) return rc;
    if (!b.revision) {
        b.revision = g_nextRevision++;
        g_bindings[mod] = b;
    }
    project::writeSnapshot(out, b.activation, b.revision);
    return CU_PROJECT_OK;
}

int matches(const CuHost* self, const CuProjectSnapshot* snap, const char* file)
{
    if (!onUiThread()) return CU_PROJECT_THREAD;
    std::string mod;
    uint64_t number = 0, revision = 0;
    if (!self || !file || !project::readSnapshot(snap, number, revision) || !liveHostId(self, mod)) return CU_PROJECT_BAD_ARG;
    constexpr size_t kMaxBytes = 4 * 32768;                 // bound before the UTF-8 path is decoded
    const std::string_view text(file, strnlen(file, kMaxBytes));
    if (text.empty() || text.size() == kMaxBytes) return CU_PROJECT_BAD_ARG;
    std::wstring name = pdata::wide(text);
    if (pdata::utf8(name) != text || !localPath(name)) return CU_PROJECT_BAD_ARG;
    Binding b;
    const int rc = compareHeld(mod, b);
    if (rc != CU_PROJECT_OK) return rc;
    if (b.revision != revision || b.activation != number) return CU_PROJECT_STALE;   // revision 0: nothing held (any more)
    if (name == b.path) return CU_PROJECT_OK;
    if (!pdata::sameName(name, b.path)) return CU_PROJECT_DIFFERENT;
    // Same name in another case: another file where the folder is case-sensitive.
    FILE_ID_INFO other{};
    LONGLONG written = 0, changed = 0;
    if (identify(name, other, written, changed) != CU_PROJECT_OK) return CU_PROJECT_UNAVAILABLE;
    return sameFile(other, b.file) ? CU_PROJECT_OK : CU_PROJECT_DIFFERENT;
}

int key(uint64_t* out)
{
    if (!onUiThread()) return CU_PROJECT_THREAD;
    if (!out) return CU_PROJECT_BAD_ARG;
    uint64_t number = 0;
    const int rc = activeNow(number);
    if (rc != CU_PROJECT_OK) return rc;
    number = projectkey::of(cb::activeRoot());
    if (!number) return CU_PROJECT_UNAVAILABLE;
    *out = number;
    return CU_PROJECT_OK;
}

int name(char* utf8, uint32_t cap, uint32_t* required)
{
    if (!onUiThread()) return CU_PROJECT_THREAD;
    if (!required || (!utf8 && cap)) return CU_PROJECT_BAD_ARG;
    uint64_t number = 0;
    const int rc = activeNow(number);
    if (rc != CU_PROJECT_OK) return rc;
    if (projectdata::saving()) return CU_PROJECT_BUSY;      // the name follows the path: it can be a backup's now
    std::wstring text;
    return cb::projectName(cb::activeRoot(), text) ? giveText(text, utf8, cap, required) : CU_PROJECT_UNAVAILABLE;
}

const void* init(std::string& why)
{
    static const CuProjectApi table{ CU_PROJECT_API_VERSION, sizeof(CuProjectApi), 0, 0,
                                     activation, activeFile, snapshot, matches, key, name };
    if (!cb::projectFileAvailable()) {
        why = "project reads are off on this Cubase build";
        return nullptr;
    }
    return &table;
}

void disconnect(const std::string& mod, bool) { g_bindings.erase(mod); }
void beforeStopMods() { g_stopping = true; g_bindings.clear(); projectkey::stop(); }

} // namespace

extern const Desc kProjectService = {
    CU_SVC_PROJECT_NAME, CU_PROJECT_API_VERSION, true, init, disconnect, beforeStopMods, nullptr, nullptr
};

} // namespace cucu::service
