// Read-only project file checks. The existing model and project writer supply
// the two epochs. Nothing here creates project data or changes the project.
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <cubays/service_project_identity.h>
#include "cubase.h"
#include "model.h"
#include "projectdata.h"
#include "projectdata_logic.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_logic.h"

namespace cucu {
bool liveHostId(const CuHost*, std::string&); // api.cpp
}

namespace cucu::service {
namespace {

constexpr size_t kIdentityV1 = 24;
struct Binding {
    uint64_t project = 0, save = 0, revision = 0;
    std::wstring path;
    FILE_ID_INFO file{};
};
std::map<std::string, Binding> bindings; // at most one snapshot per live mod
uint64_t nextRevision = 1;
bool stopping = false;

bool sameFile(const FILE_ID_INFO& a, const FILE_ID_INFO& b)
{
    return a.VolumeSerialNumber == b.VolumeSerialNumber &&
           !std::memcmp(&a.FileId, &b.FileId, sizeof(a.FileId));
}

// Accept ordinary absolute DOS paths only. Never resolve user input relative
// to the process directory or probe arbitrary files on behalf of a mod.
bool projectPath(std::wstring& path)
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

int identify(const std::wstring& path, FILE_ID_INFO& id)
{
    const auto drive = GetDriveTypeW(path.substr(0, 3).c_str());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE) return CU_ID_UNAVAILABLE;
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND ? CU_ID_UNSAVED : CU_ID_UNAVAILABLE;
    }
    struct Close { HANDLE h; ~Close() { CloseHandle(h); } } close{h};
    FILE_ATTRIBUTE_TAG_INFO attr{};
    FILE_STANDARD_INFO info{};
    if (GetFileType(h) != FILE_TYPE_DISK ||
        !GetFileInformationByHandleEx(h, FileAttributeTagInfo, &attr, sizeof attr) ||
        (attr.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)) ||
        !GetFileInformationByHandleEx(h, FileStandardInfo, &info, sizeof info) ||
        info.DeletePending || info.NumberOfLinks != 1 ||
        !GetFileInformationByHandleEx(h, FileIdInfo, &id, sizeof id)) return CU_ID_UNAVAILABLE;
    const FILE_ID_128 empty{};
    if (!std::memcmp(&id.FileId, &empty, sizeof empty)) return CU_ID_UNAVAILABLE;

    // Check the resolved name as well as the volume/file ID. Reject junctions
    // and short aliases instead of silently changing the authorized path.
    std::wstring finalName(path.size() + 5, L'\0');
    DWORD n = GetFinalPathNameByHandleW(h, finalName.data(), static_cast<DWORD>(finalName.size()), 0);
    if (n != path.size() + 4 || finalName.compare(0, 4, L"\\\\?\\") != 0 ||
        !pdata::sameName(path, std::wstring_view(finalName.data() + 4, n - 4))) return CU_ID_UNAVAILABLE;
    return CU_ID_OK;
}

int observe(Binding& b)
{
    if (!cb::projectFileAvailable() || !projectdata::saveGeneration(b.save)) return CU_ID_UNAVAILABLE;
    if (!b.save) return CU_ID_BUSY;
    void* root = cb::activeRoot();
    if (!root) return CU_ID_NO_PROJECT;
    b.project = model::projectGeneration(root);
    if (!b.project) return CU_ID_BUSY;
    if (!cb::activeProjectFile(b.path) || !projectPath(b.path)) return CU_ID_UNAVAILABLE;
    const int rc = identify(b.path, b.file);
    if (rc != CU_ID_OK) return rc;
    uint64_t save = 0;
    if (!projectdata::saveGeneration(save) || save != b.save || cb::activeRoot() != root ||
        model::projectGeneration(root) != b.project) return CU_ID_BUSY;
    return CU_ID_OK;
}

// Revalidate on every call. Lost evidence drops the old preview even if
// the next read happens to find the same name and file again.
int current(const CuHost* owner, const CuProjectIdentity* expected, Binding& b)
{
    std::string mod;
    if (stopping) return CU_ID_UNAVAILABLE;
    if (!owner || !liveHostId(owner, mod)) return CU_ID_INVALID;
    CuProjectIdentity id{};
    if (expected && (!abi::copyIn(expected, kIdentityV1, id) || id.reserved || !id.project || !id.revision))
        return CU_ID_INVALID;

    const int rc = observe(b);
    if (rc != CU_ID_OK) {
        bindings.erase(mod);
        return rc;
    }
    auto it = bindings.find(mod);
    if (it != bindings.end()) {
        const auto& last = it->second;
        if (last.project == b.project && last.save == b.save && last.path == b.path && sameFile(last.file, b.file))
            b.revision = last.revision;
        else
            bindings.erase(it);
    }
    if (expected) {
        if (!b.revision) return CU_ID_STALE;
        const CuProjectIdentity now{sizeof(CuProjectIdentity), 0, b.project, b.revision};
        return cuIdentityCheck(&id, &now);
    }
    if (!b.revision) {
        if (!nextRevision) return CU_ID_UNAVAILABLE;
        b.revision = nextRevision++;
        bindings.emplace(mod, b);
    }
    return CU_ID_OK;
}

int snapshot(const CuHost* owner, CuProjectIdentity* out)
{
    if (!onUiThread()) return CU_ID_THREAD;
    if (!abi::sizeOk(out, kIdentityV1)) return CU_ID_INVALID;
    Binding b;
    int rc = current(owner, nullptr, b);
    if (rc == CU_ID_OK) abi::copyOut(out, CuProjectIdentity{sizeof(*out), 0, b.project, b.revision});
    return rc;
}

int matches(const CuHost* owner, const CuProjectIdentity* expected, const char* path)
{
    if (!onUiThread()) return CU_ID_THREAD;
    if (!expected || !path) return CU_ID_INVALID;
    constexpr size_t maxBytes = 4 * 32768; // bound before decoding the UTF-8 path
    const size_t length = strnlen(path, maxBytes);
    if (!length || length == maxBytes) return CU_ID_INVALID;
    std::string_view input(path, length);
    auto name = pdata::wide(input);
    if (pdata::utf8(name) != input || !projectPath(name)) return CU_ID_INVALID;
    Binding b;
    int rc = current(owner, expected, b);
    if (rc != CU_ID_OK) return rc;
    if (name == b.path) return CU_ID_OK;
    if (!pdata::sameName(name, b.path)) return CU_ID_DIFFERENT;
    // Windows also supports case-sensitive directories.
    FILE_ID_INFO file{};
    if (identify(name, file) != CU_ID_OK) return CU_ID_UNAVAILABLE;
    return sameFile(file, b.file) ? CU_ID_OK : CU_ID_DIFFERENT;
}

int activeProjectFile(const CuHost* owner, const CuProjectIdentity* expected, char* out, uint32_t cap, uint32_t* required)
{
    if (!onUiThread()) return CU_ID_THREAD;
    if (!expected || !required || (!out && cap)) return CU_ID_INVALID;
    Binding b;
    int rc = current(owner, expected, b);
    if (rc != CU_ID_OK) return rc;
    auto text = pdata::utf8(b.path);
    if (text.empty() || pdata::wide(text) != b.path) return CU_ID_UNAVAILABLE;
    *required = static_cast<uint32_t>(text.size() + 1);
    if (cap < *required) return CU_ID_SHORT;
    std::memcpy(out, text.c_str(), *required);
    return CU_ID_OK;
}

const void* init(std::string& why)
{
    static const CuProjectIdentityApi table{
        CU_PROJECT_IDENTITY_API_VERSION, sizeof(CuProjectIdentityApi), 0, 0,
        snapshot, matches, activeProjectFile
    };
    if (!cb::projectFileAvailable()) {
        why = "project file layout unavailable";
        return nullptr;
    }
    return &table;
}

void disconnect(const std::string& mod, bool) { bindings.erase(mod); }
void shutdown() { stopping = true; bindings.clear(); }

} // namespace

extern const Desc kProjectIdentityService = {
    CU_SVC_PROJECT_IDENTITY_NAME, CU_PROJECT_IDENTITY_API_VERSION, true,
    init, disconnect, shutdown, nullptr, nullptr
};

} // namespace cucu::service
