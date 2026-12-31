#pragma once
// Core service "cubays.exp.popup": which popup gets a key, and where a popup stands. No Windows, no Cubase: checked by
// loader/selftest/service_popup_selftest.cpp.
#include <algorithm>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

namespace cucu::service::popup {

// The codes that the keypad and the other keys share: only the "extended" bit of the message tells them apart.
inline bool ofKeypad(uint32_t vk, bool extended)
{
    constexpr uint32_t kReturn = 0x0D, kClear = 0x0C, kPageUp = 0x21, kDown = 0x28, kInsert = 0x2D, kDelete = 0x2E, kNumpad0 = 0x60, kDivide = 0x6F;
    if (vk == kReturn) return extended;
    if (vk == kClear || (vk >= kNumpad0 && vk <= kDivide)) return true;
    return !extended && ((vk >= kPageUp && vk <= kDown) || vk == kInsert || vk == kDelete);
}

struct Press { uint32_t vk = 0; bool extended = false, repeat = false, modified = false; };
struct Choice { uint64_t popup = 0; std::vector<uint32_t> keys; };       // of those that may take one now, the oldest first

// A press belongs to one popup until the key is released, also when that popup closes meanwhile: Cubase sees none of it. A press
// that began as Cubase's stays Cubase's.
class Keys {
public:
    struct Answer { bool taken = false; uint64_t popup = 0; };           // popup 0: taken for one that is closed, for nobody now
    template <class Open> Answer down(const Press& p, Open mayTake)      // mayTake: vector<Choice>(), asked for a new press only
    {
        const auto at = held_.find(p.vk);
        if (p.repeat) return at == held_.end() ? Answer{} : Answer{ true, at->second };
        if (at != held_.end()) held_.erase(at);                          // its release went to another program
        if (p.modified || ofKeypad(p.vk, p.extended)) return {};
        const std::vector<Choice> open = mayTake();
        const auto it = std::find_if(open.rbegin(), open.rend(), [&](const Choice& c) { return std::find(c.keys.begin(), c.keys.end(), p.vk) != c.keys.end(); });
        if (it == open.rend()) return {};
        held_[p.vk] = it->popup;
        return { true, it->popup };
    }
    bool up(uint32_t vk) { return held_.erase(vk) != 0; }                // true: Cubase does not see it
    void closed(uint64_t popup) { for (auto& [vk, of] : held_) if (of == popup) of = 0; }
    bool any() const { return !held_.empty(); }
private:
    std::unordered_map<uint32_t, uint64_t> held_;
};

struct Px { int l = 0, t = 0, r = 0, b = 0; bool operator==(const Px&) const = default; };

// Its size stays; a popup that is larger than the monitor shows its upper left corner.
inline Px keptIn(Px p, const Px& room)
{
    const int dx = std::max(room.l - p.l, std::min(0, room.r - p.r)), dy = std::max(room.t - p.t, std::min(0, room.b - p.b));
    return { p.l + dx, p.t + dy, p.r + dx, p.b + dy };
}

// `x`, `y`: a point of the window's client area on the screen; w, h: in units of `scale` pixels.
inline std::optional<Px> placed(double x, double y, double w, double h, double scale)
{
    constexpr double kMost = 1 << 20;
    for (const double v : { x, y, w, h, scale }) if (!std::isfinite(v) || std::fabs(v) > kMost) return std::nullopt;
    const int l = static_cast<int>(std::lround(x)), t = static_cast<int>(std::lround(y));
    return Px{ l, t, l + static_cast<int>(std::lround(w * scale)), t + static_cast<int>(std::lround(h * scale)) };
}

} // namespace cucu::service::popup
