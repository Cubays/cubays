// Link the actual provider and SDK getter. Only the host, model and save
// observations are stand-ins. The file checks run on a real local volume.
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <cubays/service_project_identity.h>
#include "cubase.h"
#include "model.h"
#include "projectdata.h"
#include "projectdata_logic.h"
#include "runtime.h"
#include "service_logic.h"

namespace cucu::service { extern const Desc kProjectIdentityService; }
using namespace cucu;
using namespace cucu::pdata;
using cucu::service::kProjectIdentityService;

namespace {
int checks = 0, failures = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++failures; std::printf("FAIL %d: %s\n", __LINE__, #c); } } while (0)
CuHost a{}, b{};
bool ui = true, reads = true, hooked = true;
int project;
void* root = &project;
uint64_t generation = 1, saves = 1;
std::wstring active;

const void* query(const CuHost*, const char* name, uint32_t v)
{
    std::string why;
    const auto& d = kProjectIdentityService;
    return !std::strcmp(name, d.name) && v == d.abiVersion ? d.init(why) : nullptr;
}
} // namespace

namespace cucu {
bool onUiThread() { return ui; }
bool liveHostId(const CuHost* h, std::string& s)
{
    if (h != &a && h != &b) return false;
    s = h == &a ? "first" : "second";
    return true;
}
namespace model {
uint64_t projectGeneration(void* p) { return p == root ? generation : 0; }
}
namespace cb {
bool projectFileAvailable() { return reads; }
void* activeRoot() { return root; }
bool activeProjectFile(std::wstring& path) { path = active; return !path.empty(); }
}
namespace projectdata {
bool saveGeneration(uint64_t& out) { out = saves; return hooked; }
}
} // namespace cucu

int main()
{
    a.apiVersion = CUBAYS_API_VERSION;
    a.structSize = sizeof(a);
    CHECK(!cuGetProjectIdentityApi(&a));
    a.service = query;
    b = a;
    reads = false;
    CHECK(!cuGetProjectIdentityApi(&a));
    reads = true;
    const auto* api = cuGetProjectIdentityApi(&a);
    if (!CU_SVC_HAS_FN(CuProjectIdentityApi, api, snapshot) ||
        !CU_SVC_HAS_FN(CuProjectIdentityApi, api, matches) ||
        !CU_SVC_HAS_FN(CuProjectIdentityApi, api, activeProjectFile)) return 1;
    CuProjectIdentityApi shortTable = *api;
    shortTable.structSize = CU_SERVICE_HEADER_SIZE;
    const auto* shortApi = &shortTable;
    CHECK(!CU_SVC_HAS_FN(CuProjectIdentityApi, shortApi, snapshot));

    wchar_t tmp[MAX_PATH]{}, full[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (!n || n >= MAX_PATH) return 1;
    n = GetLongPathNameW(tmp, full, MAX_PATH);
    if (!n || n >= MAX_PATH) return 1;
    const auto dir = join(full, L"cubays-identity-" + std::to_wstring(GetCurrentProcessId()) +
                                L"-" + std::to_wstring(GetTickCount64()));
    if (!CreateDirectoryW(dir.c_str(), nullptr)) return 1;
    const auto original = join(dir, L"版本.cpr"), version = join(dir, L"版本-01.cpr");
    const auto path = utf8(original), other = utf8(version);
    active = original;
    CuProjectIdentity id{sizeof(id)}, fresh{sizeof(fresh)};
    CHECK(api->snapshot(&a, &id) == CU_ID_UNSAVED);
    CHECK(writeAtomic(original, "a") && writeAtomic(version, "b"));
    CuHost unknown{};
    CHECK(api->snapshot(&unknown, &id) == CU_ID_INVALID);
    CHECK(api->snapshot(nullptr, &id) == CU_ID_INVALID);
    CHECK(api->snapshot(&a, nullptr) == CU_ID_INVALID);
    id.structSize--;
    CHECK(api->snapshot(&a, &id) == CU_ID_INVALID);
    id.structSize++;
    ui = false;
    CHECK(api->snapshot(&a, &id) == CU_ID_THREAD);
    ui = true;
    struct Extended { CuProjectIdentity base; unsigned tail; } ext{{sizeof(Extended)}, 91};
    CHECK(api->snapshot(&a, &ext.base) == CU_ID_OK && ext.base.structSize == sizeof(ext) && ext.tail == 91);
    CHECK(api->snapshot(&a, &id) == CU_ID_OK && id.revision && id.project);
    CHECK(cuIdentityCheck(&id, &ext.base) == CU_ID_OK);
    auto slash = path;
    std::replace(slash.begin(), slash.end(), '\\', '/');
    CHECK(api->matches(&a, &id, slash.c_str()) == CU_ID_OK);
    CuProjectIdentity invalid = id;
    invalid.reserved = 1;
    CHECK(api->matches(&a, &invalid, path.c_str()) == CU_ID_INVALID);
    invalid = id;
    invalid.structSize--;
    CHECK(api->matches(&a, &invalid, path.c_str()) == CU_ID_INVALID);
    invalid = id;
    invalid.revision = 0;
    CHECK(api->matches(&a, &invalid, path.c_str()) == CU_ID_INVALID);
    CHECK(api->matches(&a, &id, path.c_str()) == CU_ID_OK);
    CHECK(api->matches(&a, &id, other.c_str()) == CU_ID_DIFFERENT);
    CHECK(api->matches(&a, &id, "relative.cpr") == CU_ID_INVALID);
    CHECK(api->matches(&a, &id, "C:/a/../b.cpr") == CU_ID_INVALID);
    CHECK(api->matches(&a, &id, "C:/a.cpr:stream.cpr") == CU_ID_INVALID);
    CHECK(api->matches(&a, &id, "C:/\xff.cpr") == CU_ID_INVALID);
    CHECK(api->matches(&a, &id, "//server/share/a.cpr") == CU_ID_INVALID);
    CHECK(api->matches(&a, nullptr, path.c_str()) == CU_ID_INVALID);
    CHECK(api->snapshot(&b, &fresh) == CU_ID_OK && fresh.revision != id.revision);
    CHECK(api->matches(&b, &id, path.c_str()) == CU_ID_STALE);
    CHECK(api->matches(&b, &fresh, path.c_str()) == CU_ID_OK);
    uint32_t need = 0;
    CHECK(api->activeProjectFile(&a, &id, nullptr, 1, &need) == CU_ID_INVALID);
    CHECK(api->activeProjectFile(&a, &id, nullptr, 0, nullptr) == CU_ID_INVALID);
    CHECK(api->activeProjectFile(&a, &id, nullptr, 0, &need) == CU_ID_SHORT && need == path.size() + 1);
    std::vector<char> buf(path.size() + 1, '!');
    CHECK(api->activeProjectFile(&a, &id, buf.data(), uint32_t(path.size()), &need) == CU_ID_SHORT);
    CHECK(buf.front() == '!' && buf.back() == '!');
    CHECK(api->activeProjectFile(&a, &id, buf.data(), uint32_t(buf.size()), &need) == CU_ID_OK);
    CHECK(!std::memcmp(buf.data(), path.c_str(), buf.size()));

    // New version, return to the original path, switch away/back between reads.
    active = version;
    need = 77;
    CHECK(api->activeProjectFile(&a, &id, buf.data(), uint32_t(buf.size()), &need) == CU_ID_STALE && need == 77);
    CHECK(api->snapshot(&a, &fresh) == CU_ID_OK && fresh.project == id.project && fresh.revision != id.revision);
    CHECK(api->matches(&a, &fresh, other.c_str()) == CU_ID_OK);
    active = original;
    CHECK(api->matches(&a, &id, path.c_str()) == CU_ID_STALE);
    CHECK(api->snapshot(&a, &id) == CU_ID_OK);
    generation += 2;
    CHECK(api->matches(&a, &id, path.c_str()) == CU_ID_STALE);
    CHECK(api->snapshot(&a, &id) == CU_ID_OK);
    ++saves;
    CHECK(api->matches(&a, &id, path.c_str()) == CU_ID_STALE);
    CHECK(api->snapshot(&a, &id) == CU_ID_OK);

    // A second name for the same file is an ambiguous target.
    const auto link = join(dir, L"alias.cpr");
    if (CreateHardLinkW(link.c_str(), original.c_str(), nullptr)) {
        CHECK(api->matches(&a, &id, path.c_str()) == CU_ID_UNAVAILABLE);
        CHECK(removeFile(link));
        CHECK(api->matches(&a, &id, path.c_str()) == CU_ID_STALE);
        CHECK(api->snapshot(&a, &id) == CU_ID_OK);
    }

    // Same spelling, new file ID, without a reported save.
    CHECK(writeAtomic(original, "replacement"));
    CHECK(api->matches(&a, &id, path.c_str()) == CU_ID_STALE);
    CHECK(api->snapshot(&a, &id) == CU_ID_OK);
    kProjectIdentityService.onModDisconnect("first", false);
    CHECK(api->matches(&a, &id, path.c_str()) == CU_ID_STALE);
    CHECK(api->snapshot(&a, &id) == CU_ID_OK);
    saves = 0;
    CHECK(api->matches(&a, &id, path.c_str()) == CU_ID_BUSY);
    saves = 2;
    CHECK(api->matches(&a, &id, path.c_str()) == CU_ID_STALE);
    hooked = false;
    CHECK(api->snapshot(&a, &fresh) == CU_ID_UNAVAILABLE);
    hooked = true;
    generation = 0;
    CHECK(api->snapshot(&a, &fresh) == CU_ID_BUSY);
    generation = 3;
    root = nullptr;
    CHECK(api->snapshot(&a, &fresh) == CU_ID_NO_PROJECT);
    root = &project;
    active.clear();
    CHECK(api->snapshot(&a, &fresh) == CU_ID_UNAVAILABLE);
    active = join(dir, L"auto.bak");
    CHECK(api->snapshot(&a, &fresh) == CU_ID_UNAVAILABLE);
    active = original;
    CHECK(api->snapshot(&a, &fresh) == CU_ID_OK);
    reads = false;
    CHECK(api->matches(&a, &fresh, path.c_str()) == CU_ID_UNAVAILABLE);
    reads = true;
    CHECK(api->matches(&a, &fresh, path.c_str()) == CU_ID_STALE);
    kProjectIdentityService.onBeforeStopMods();
    CHECK(api->snapshot(&a, &fresh) == CU_ID_UNAVAILABLE);
    CHECK(removeFile(original) && removeFile(version));
    CHECK(RemoveDirectoryW(dir.c_str()));
    std::printf("project identity selftest: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
