#pragma once
// Pure offline-testable logic for core service "cubays.exp.mixer_history" v1 (service_mixer_history.cpp).
// No Cubase or Windows calls; exercised by loader/selftest/service_mixer_history_selftest.cpp.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
#include <cubays/service_mixer_history.h>
#include "service_abi_logic.h"

namespace cucu::service::mixer_history::logic {

// The size each struct had in the first version of the service: the smallest structSize the service accepts (see
// service_abi_logic.h). A field added later goes behind these sizes, and they stay as they are.
inline constexpr size_t kChangeInfoV1       = 40;
inline constexpr size_t kTrackerStateV1     = 72;
inline constexpr size_t kKeyStatusV1        = 12;
inline constexpr size_t kHistoryCallbacksV1 = 64;
static_assert(sizeof(CuMixerChangeInfo) >= kChangeInfoV1, "CuMixerChangeInfo shrank");
static_assert(sizeof(CuMixerTrackerState) >= kTrackerStateV1, "CuMixerTrackerState shrank");
static_assert(sizeof(CuMixerKeyStatus) >= kKeyStatusV1, "CuMixerKeyStatus shrank");
static_assert(sizeof(CuMixerHistoryCallbacks) >= kHistoryCallbacksV1, "CuMixerHistoryCallbacks shrank");

// What the finish step of a carrier entry (the commit into Cubase's History) found wrong with an entry the construct
// step built: CU_CAR_OK when it can be committed. The construct step has its own no-channel code (CU_CAR_NO_CHANNEL):
// the two stages report different codes so a mod can tell "nothing could be built" from "built, but not committed".
inline int carrierFinishDiag(bool hasChannel, int changeCount)
{
    if (!hasChannel) return CU_CAR_NO_CHANNEL_AT_COMMIT;
    if (changeCount <= 0) return CU_CAR_EMPTY_ACTION;
    return CU_CAR_OK;
}

// keepApart: Cubase notes the time of a row when it makes it, some 0.3 seconds after the last move, and joins the next move of
// the same values to it for 10 seconds. So the time is taken away after that row was made. Armed until the values that were
// waiting are in the history, or kIdles idles went by without any (the write changed nothing).
class KeepApart {
public:
    void arm(uintptr_t project) { project_ = project; sawPending_ = false; idles_ = 0; }
    bool armed() const { return project_ != 0; }
    // Cubase's idle has run: was a value waiting before it, is one after it. True: take the time away now.
    bool afterIdle(uintptr_t project, bool pendingBefore, bool pendingAfter)
    {
        if (!armed()) return false;
        if (project != project_) { project_ = 0; return false; }
        sawPending_ = sawPending_ || pendingBefore || pendingAfter;
        if (pendingAfter) return false;
        if (sawPending_ || ++idles_ >= kIdles) project_ = 0;
        return true;
    }
private:
    static constexpr int kIdles = 3;
    uintptr_t project_ = 0;
    bool      sawPending_ = false;
    int       idles_ = 0;
};

// Cubase makes a row only when no value waits any more, and it never takes one off its list whose device is gone (written, and its
// track removed within the 0.3 seconds): no row at all then until the project is closed. So these, as soon as another value is ready.
template <class StatusOf> std::vector<CuMixerValueKey> keysInTheWay(const std::vector<CuMixerValueKey>& pending, StatusOf statusOf)
{
    std::vector<CuMixerValueKey> gone;
    bool ready = false;
    for (const CuMixerValueKey& k : pending) {
        const CuMixerKeyStatus s = statusOf(k);
        if (!s.alive) gone.push_back(k);
        else if (!s.isEditing) ready = true;
    }
    if (!ready) gone.clear();
    return gone;
}

// Gate decision precedence: CU_MH_DENY > CU_MH_ALLOW > CU_MH_PASS (falls back to origResult).
inline uint8_t combineGateDecisions(uint8_t origResult, const std::vector<int>& decisions)
{
    bool anyAllow = false;
    for (int d : decisions) {
        if (d == CU_MH_DENY) return 0;
        if (d == CU_MH_ALLOW) anyAllow = true;
    }
    return anyAllow ? 1 : (origResult ? 1 : 0);
}

// Monotonic bidirectional live handle table (CuMixerChangeId <-> GDeviceChange*).
// ABA-safe: erased ids are never reused.
class ChangeIdTable {
public:
    // Find-or-insert (used by initFromInstanceId, doUndo, doRedo): preserves existing id on Case A rebind.
    CuMixerChangeId findOrInsert(void* ptr)
    {
        if (!ptr) return 0;
        auto it = ptrToId_.find(ptr);
        if (it != ptrToId_.end()) return it->second;
        CuMixerChangeId id = nextId_++;
        ptrToId_.emplace(ptr, id);
        idToPtr_.emplace(id, ptr);
        return id;
    }

    // Lookup-only (used by hkFormatName, R2-L5): returns 0 if ptr is not tracked.
    CuMixerChangeId lookup(void* ptr) const
    {
        if (!ptr) return 0;
        auto it = ptrToId_.find(ptr);
        return it == ptrToId_.end() ? 0 : it->second;
    }

    // Resolve live handle -> raw pointer (nullptr if unknown/freed).
    void* resolve(CuMixerChangeId id) const
    {
        if (!id) return nullptr;
        auto it = idToPtr_.find(id);
        return it == idToPtr_.end() ? nullptr : it->second;
    }

    // Erase by raw pointer (used by hkChangeDtor): returns false for unknown pointers without minting an id.
    bool eraseByPtr(void* ptr, CuMixerChangeId& idOut)
    {
        idOut = 0;
        if (!ptr) return false;
        auto it = ptrToId_.find(ptr);
        if (it == ptrToId_.end()) return false;
        idOut = it->second;
        idToPtr_.erase(idOut);
        ptrToId_.erase(it);
        return true;
    }

    void clear()
    {
        idToPtr_.clear();
        ptrToId_.clear();
    }

    size_t size() const { return idToPtr_.size(); }

private:
    CuMixerChangeId nextId_ = 1;
    std::unordered_map<CuMixerChangeId, void*> idToPtr_;
    std::unordered_map<void*, CuMixerChangeId> ptrToId_;
};

// Computes "<device prefix> / <suffix>" from Cubase's formatted action title ("<device> / <param>").
// Matches vsthistory.cpp::carrierTitle verbatim.
inline std::u16string computeCarrierTitle(const std::wstring& curActionTitle,
                                          const std::wstring& anchor,
                                          const std::wstring& suffix)
{
    std::wstring anchorSuffix = L" / " + anchor;
    size_t pos = std::wstring::npos;
    if (!anchor.empty() && curActionTitle.size() >= anchorSuffix.size() &&
        curActionTitle.compare(curActionTitle.size() - anchorSuffix.size(), anchorSuffix.size(), anchorSuffix) == 0) {
        pos = curActionTitle.size() - anchorSuffix.size();
    } else {
        pos = curActionTitle.find(L" / ");
    }
    std::wstring prefix = (pos == std::wstring::npos) ? curActionTitle : curActionTitle.substr(0, pos);
    std::u16string out(prefix.begin(), prefix.end());
    if (!out.empty()) out += u" / ";
    out.append(suffix.begin(), suffix.end());
    return out;
}

// Count-or-fill helper for listPendingKeys / listStagedKeys.
inline size_t fillKeyList(const std::vector<CuMixerValueKey>& keys, CuMixerValueKey* out, size_t cap)
{
    if (!out || cap == 0) return keys.size();
    size_t n = std::min(cap, keys.size());
    for (size_t i = 0; i < n; ++i) out[i] = keys[i];
    return keys.size();
}

struct Sub {
    int                     token = 0;
    std::string             owner;
    CuMixerHistoryCallbacks cbs{};
    void*                   user = nullptr;
};

// UI-thread subscription table with unload / shutdown lockout, cross-mod ownership check,
// and logical OR of CU_MH_FLAG_FIXUP_CHANNEL_BIND across active subscribers.
class SubTable {
public:
    int subscribe(const std::string& owner, const CuMixerHistoryCallbacks& cbs, void* user)
    {
        if (shuttingDown_ || owner.empty() || unloading_.count(owner)) return 0;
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

    bool fixupChannelBindActive() const
    {
        for (const auto& s : subs_)
            if ((s.cbs.flags & CU_MH_FLAG_FIXUP_CHANNEL_BIND) != 0) return true;
        return false;
    }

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

} // namespace cucu::service::mixer_history::logic
