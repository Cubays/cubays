#pragma once
// Pure offline-testable logic for core service "cubays.exp.plugins" v1 (service_plugins.cpp).
// No Cubase or Windows calls; exercised by loader/selftest/service_plugins_selftest.cpp.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <vector>
#include <cubays/service_plugins.h>
#include "service_abi_logic.h"

namespace cucu::service::plugins::logic {

// The size each struct had in the first version of the service: the smallest structSize the service accepts (see
// service_abi_logic.h). A field added later goes behind these sizes, and they stay as they are.
inline constexpr size_t kDeviceInfoV1     = 80;
inline constexpr size_t kStateViewV1      = 128;
inline constexpr size_t kStateMetaV1      = 32;
inline constexpr size_t kParamInfoV1      = 524;
inline constexpr size_t kEventCallbacksV1 = 32;
inline constexpr size_t kPrintV1          = 304;
static_assert(sizeof(CuPluginDeviceInfo) >= kDeviceInfoV1, "CuPluginDeviceInfo shrank");
static_assert(sizeof(CuPluginStateView) >= kStateViewV1, "CuPluginStateView shrank");
static_assert(sizeof(CuPluginStateMeta) >= kStateMetaV1, "CuPluginStateMeta shrank");
static_assert(sizeof(CuPluginParamInfo) >= kParamInfoV1, "CuPluginParamInfo shrank");
static_assert(sizeof(CuPluginEventCallbacks) >= kEventCallbacksV1, "CuPluginEventCallbacks shrank");
static_assert(sizeof(CuPluginPrint) >= kPrintV1, "CuPluginPrint shrank");

// Of `n` devices, at(i) (NULL = none there), the one that says this id itself; NULL = none does.
template <class At, class IdOf>
void* withOwnId(int32_t n, uint64_t id, At at, IdOf idOf)
{
    for (int32_t i = 0; id && i < n; ++i) {
        uint64_t own = 0;
        if (void* dev = at(i); dev && idOf(dev, &own) && own == id) return dev;
    }
    return nullptr;
}

// Extracts the class id prefix from a PDeviceNode name ("<32 hex>-<instance>"): stops at '-' or after 32 chars,
// non-ASCII becomes '?'. Matches vhlogic::classIdFromNodeName verbatim.
inline std::string classIdFromNodeName(const std::wstring& nodeName)
{
    std::string out;
    out.reserve(32);
    for (wchar_t c : nodeName) {
        if (c == L'-' || out.size() >= 32) break;
        out.push_back(static_cast<char>(c < 128 ? c : '?'));
    }
    return out;
}

// Filter predicate for CuPluginsApi::list() (R2-L4):
// - filterFlags == 0 selects nothing.
// - CU_PLIST_RACK_INSTRUMENTS selects bound rack instruments (rackOutputActive == true).
// - CU_PLIST_UNBOUND_RACK independently selects unbound rack instruments (rackOutputActive == false),
//   so it works both standalone and OR'd with CU_PLIST_RACK_INSTRUMENTS.
inline bool listFilterMatches(uint32_t filterFlags, CuPluginDeviceKind kind, bool rackOutputActive, bool editorOpen)
{
    if (filterFlags == 0) return false;
    switch (kind) {
    case CU_PDEV_TRACK_INSTRUMENT:
        return (filterFlags & CU_PLIST_TRACK_INSTRUMENTS) != 0;
    case CU_PDEV_RACK_INSTRUMENT:
        return rackOutputActive ? ((filterFlags & CU_PLIST_RACK_INSTRUMENTS) != 0)
                                : ((filterFlags & CU_PLIST_UNBOUND_RACK) != 0);
    case CU_PDEV_INSERT:
        return editorOpen && ((filterFlags & CU_PLIST_OPEN_INSERTS) != 0);
    case CU_PDEV_NONE:
    default:
        return false;
    }
}

// Count-or-fill helper for CuPluginsApi::list() (R2-L4: out == NULL with any cap is count-only).
inline size_t fillListEntries(const std::vector<CuPluginListEntry>& matched, CuPluginListEntry* out, size_t cap)
{
    if (!out || cap == 0) return matched.size();
    size_t n = std::min(cap, matched.size());
    for (size_t i = 0; i < n; ++i) out[i] = matched[i];
    return matched.size();
}

// Size check for readState (maxBytes == 0 means no cap).
inline CuPluginStateStatus checkReadStateSize(size_t totalBytes, size_t maxBytes)
{
    if (maxBytes > 0 && totalBytes > maxBytes) return CU_PSTATE_TOO_BIG;
    return CU_PSTATE_OK;
}

// Guard check for writeState: instanceToken == 0 skips compPtr check; classId == "" skips class check.
inline bool writeStateMatchesTarget(uint64_t wantToken, const char* wantClassId,
                                    uint64_t actualToken, const std::string& actualClassId)
{
    if (wantToken != 0 && actualToken != wantToken) return false;
    if (wantClassId && wantClassId[0] != '\0' && actualClassId != wantClassId) return false;
    return true;
}

struct Sub {
    int                    token = 0;
    std::string            owner;
    CuPluginEventCallbacks cbs{};
    void*                  user = nullptr;
};

// UI-thread subscription table with unload / shutdown lockout and cross-mod ownership check.
class SubTable {
public:
    int subscribe(const std::string& owner, const CuPluginEventCallbacks& cbs, void* user)
    {
        if (shuttingDown_ || owner.empty() || unloading_.count(owner)) return 0;
        if (!cbs.onRestartComponent && !cbs.onLoadPresetBegin && !cbs.onLoadPresetEnd) return 0;
        int tok = nextToken_++;
        if (nextToken_ <= 0) nextToken_ = 1;
        subs_.push_back({ tok, owner, cbs, user });
        return tok;
    }

    bool unsubscribe(const std::string& owner, int token)
    {
        if (owner.empty() || token <= 0) return false;
        for (auto it = subs_.begin(); it != subs_.end(); ++it) {
            if (it->token == token) {
                if (it->owner != owner) return false;   // cross-mod unsubscribe rejected
                subs_.erase(it);
                return true;
            }
        }
        return false;
    }

    void beginUnload(const std::string& owner)
    {
        if (owner.empty()) return;
        unloading_.insert(owner);
        dropOwner(owner);
    }

    void disconnect(const std::string& owner)
    {
        if (owner.empty()) return;
        dropOwner(owner);
        unloading_.erase(owner);
    }

    void beforeStopMods()
    {
        shuttingDown_ = true;
        subs_.clear();
        unloading_.clear();
    }

    bool shuttingDown() const { return shuttingDown_; }
    bool empty() const { return subs_.empty(); }
    size_t size() const { return subs_.size(); }

    std::vector<Sub> snapshot() const { return subs_; }

    bool isLive(int token) const
    {
        for (const auto& s : subs_)
            if (s.token == token) return true;
        return false;
    }

private:
    void dropOwner(const std::string& owner)
    {
        subs_.erase(std::remove_if(subs_.begin(), subs_.end(),
                                   [&](const Sub& s) { return s.owner == owner; }),
                    subs_.end());
    }

    std::vector<Sub>      subs_;
    std::set<std::string> unloading_;
    int                   nextToken_ = 1;
    bool                  shuttingDown_ = false;
};

} // namespace cucu::service::plugins::logic
