#pragma once
// Pure offline-testable logic of the parameter functions of "cubays.exp.plugins" (service_plugins_params.cpp): the
// parameter generation of a plug-in, the open edit gestures per mod and the ParamID lookup. No Cubase or Windows calls;
// exercised by loader/selftest/service_plugins_selftest.cpp.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#include <cubays/service_plugins.h>

namespace cucu::service::plugins::logic {

// The sizes the structs had in 1.3.0, their first version (see service_plugins_logic.h).
inline constexpr size_t kParamDescV1  = 1568;
inline constexpr size_t kAutomationV1 = 16;
static_assert(sizeof(CuPluginParamDesc) >= kParamDescV1, "CuPluginParamDesc shrank");
static_assert(sizeof(CuPluginAutomation) >= kAutomationV1, "CuPluginAutomation shrank");

// CuPluginsApi::paramGeneration. A plug-in is tracked from the first time somebody asks for it. Every new number comes
// from one counter, so an id that was dropped and comes back never repeats one. `controller` tells one plug-in instance
// from the next behind the same id; `offThread` counts restarts reported off the UI thread, where nothing says which
// plug-in it was: they count for every tracked one.
class Generations {
public:
    int current(uint64_t id, const void* controller, uint32_t offThread)
    {
        Rec& r = recs_[id];
        if (r.gen == 0 || r.controller != controller || r.offThread != offThread) r = { ++last_, controller, offThread };
        return r.gen;
    }
    void restarted(uint64_t id)
    {
        if (auto it = recs_.find(id); it != recs_.end()) it->second.gen = ++last_;
    }
    size_t size() const { return recs_.size(); }
    template <class Alive> void prune(Alive alive)
    {
        for (auto it = recs_.begin(); it != recs_.end();) it = alive(it->first) ? std::next(it) : recs_.erase(it);
    }

private:
    struct Rec { int gen = 0; const void* controller = nullptr; uint32_t offThread = 0; };
    std::map<uint64_t, Rec> recs_;
    int last_ = 0;
};

// The open begin / end gestures: at most one per (plug-in, parameter, mod), with the controller beginEdit went to.
class Gestures {
public:
    struct Key {
        uint64_t    id;
        uint32_t    paramId;
        std::string owner;
        bool operator<(const Key& o) const { return std::tie(id, paramId, owner) < std::tie(o.id, o.paramId, o.owner); }
    };
    enum class State { None, Open, OtherInstance };   // OtherInstance: begun on an instance that is not behind the id any more

    State state(const Key& k, const void* controller) const
    {
        auto it = open_.find(k);
        return it == open_.end() ? State::None : it->second == controller ? State::Open : State::OtherInstance;
    }
    void begin(const Key& k, const void* controller) { open_[k] = controller; }
    bool end(const Key& k) { return open_.erase(k) != 0; }
    size_t size() const { return open_.size(); }
    // Takes out and returns the gestures of one mod (nullptr: of all).
    std::vector<std::pair<Key, const void*>> take(const std::string* owner)
    {
        std::vector<std::pair<Key, const void*>> out;
        for (auto it = open_.begin(); it != open_.end();) {
            if (owner && it->first.owner != *owner) { ++it; continue; }
            out.emplace_back(it->first, it->second);
            it = open_.erase(it);
        }
        return out;
    }

private:
    std::map<Key, const void*> open_;
};

// The ParamIDs of the plug-in asked about last, so that a check does not walk thousands of parameters each time.
class ParamIds {
public:
    bool holds(uint64_t id, int generation, int count) const
    {
        return id != 0 && id == id_ && generation == generation_ && count == count_;
    }
    void set(uint64_t id, int generation, int count, std::vector<uint32_t> ids)
    {
        std::sort(ids.begin(), ids.end());
        id_ = id;
        generation_ = generation;
        count_ = count;
        ids_ = std::move(ids);
    }
    bool has(uint32_t paramId) const { return std::binary_search(ids_.begin(), ids_.end(), paramId); }

private:
    uint64_t id_ = 0;
    int generation_ = 0, count_ = 0;
    std::vector<uint32_t> ids_;
};

// The value tag Cubase gives a VST3 parameter; false when it does not fit one.
inline bool tagOf(uint32_t paramId, uint32_t tagBase, int32_t& tag)
{
    if (tagBase == 0 || tagBase > static_cast<uint32_t>(INT32_MAX) || paramId > static_cast<uint32_t>(INT32_MAX) - tagBase)
        return false;
    tag = static_cast<int32_t>(paramId + tagBase);
    return true;
}

// The way back; false: the value with this tag is no parameter of the plug-in, but one of Cubase's own.
inline bool paramOf(int32_t tag, uint32_t tagBase, uint32_t& paramId)
{
    if (tagBase == 0 || tag < 0 || static_cast<uint32_t>(tag) < tagBase) return false;
    paramId = static_cast<uint32_t>(tag) - tagBase;
    return true;
}

} // namespace cucu::service::plugins::logic
