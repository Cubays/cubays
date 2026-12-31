#pragma once
// The Cubase-free rules behind the settings page's additions of 1.3.0 (selftest: settinglist_selftest.cpp): the options a
// mod supplies for a choice while it runs, and that a mod's button runs once at a time.
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <cubays/service_settings.h>

namespace cucu::settinglist {

struct Option {
    std::string value, label;
    bool operator==(const Option&) const = default;
};

// Copies what a mod handed over; false: not usable (nothing of it is taken).
inline bool take(const CuSettingOption* options, int32_t count, std::vector<Option>& out)
{
    out.clear();
    if (count < 0 || count > CU_SETTINGS_MAX_OPTIONS || (count && !options)) return false;
    for (int32_t i = 0; i < count; ++i) {
        const char* value = options[i].value;
        const char* label = options[i].label;
        if (!value || !*value || !label || !*label || strnlen(value, CU_SETTINGS_MAX_TEXT + 1) > CU_SETTINGS_MAX_TEXT) return false;
        for (const Option& o : out)
            if (o.value == value) return false;
        out.push_back({ value, label });
    }
    return true;
}

// Which mods' button callbacks are on their way or running (a file dialog may hold one for long). `image` tells one load
// of a mod from the next, so a callback that never ran cannot block a reloaded mod.
class Presses {
public:
    bool begin(const std::string& mod, const void* image)      // false: one of this mod is still running
    {
        auto [it, fresh] = running_.try_emplace(mod, image);
        if (!fresh && it->second == image) return false;
        it->second = image;
        return true;
    }
    void end(const std::string& mod, const void* image)
    {
        auto it = running_.find(mod);
        if (it != running_.end() && it->second == image) running_.erase(it);
    }
    void forget(const std::string& mod) { running_.erase(mod); }

private:
    std::map<std::string, const void*> running_;
};

// A click on a mod's button: `run` (the mod's callback) is queued once. False: the mod is still busy with the last one.
template <class Queue, class Run>
bool pressOnce(Presses& presses, const std::string& mod, const void* image, Queue&& queue, Run run)
{
    if (!presses.begin(mod, image)) return false;
    queue([&presses, mod, image, run] {
        run();
        presses.end(mod, image);
    });
    return true;
}

// The page's side of it, inside the click itself (`value` 1; 0 is the release). The mod is asked now: queued work stands still
// while a mod has a dialog open, so a click that only queued the question would come through once the dialog is closed.
// `queueReset` queues what lets the button go again. False: dropped.
template <class Reset, class Press>
bool clickButton(int value, Reset&& queueReset, Press&& press)
{
    if (!value) return true;
    queueReset();
    return press();
}

} // namespace cucu::settinglist
