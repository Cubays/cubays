#pragma once
// The pure parts of childview.cpp: what this process takes over from a finished write of window-rects.json, which window is
// the active project's, and whether a close the core makes waits. Header only, no Cubase and no Windows here: the selftest runs
// it offline.
#include <map>
#include <set>
#include <string>
#include <vector>

namespace cucu::childview {

// `written`: the changes the write was started with (key -> value). `disk`: what the file held before the write. `rects`: this
// process's view, `pending`: its keys not written yet; both are changed in place. A failed write (`ok` false) changes nothing.
inline void takeOverWrite(bool ok, const std::map<std::string, std::string>& written, const std::map<std::string, std::string>& disk,
                          std::map<std::string, std::string>& rects, std::set<std::string>& pending)
{
    if (!ok) return;
    for (auto& [k, v] : written) {
        auto it = rects.find(k);
        if (it != rects.end() && it->second == v) pending.erase(k);     // not changed again meanwhile
    }
    // Other processes' keys. Not the ones just written: `disk` is older than the write, `rects` already has what went out.
    for (auto& [k, v] : disk) if (!pending.count(k) && !written.count(k)) rects[k] = v;
}

// The project window of the active project. `told`: Cubase named it (`own`, null while that project has no window yet); then
// nothing else counts, since at a project switch the window in front is still the old project's. Else `front`, the active
// window, when it is one of the project windows (`all`, topmost first), else the topmost.
template <class Window>
Window chooseProjectWindow(bool told, Window own, const std::vector<Window>& all, Window front)
{
    if (told) return own;
    for (Window w : all) if (w == front) return w;
    return all.empty() ? Window{} : all.front();
}

// A window's state when the core closes it for a reason (project changed, project window gone).
struct CloseState {
    bool enabled;         // it takes input
    bool disabledByUs;    // the core disabled it, to follow its project window
    bool onScreen;        // visible and not minimised: a dialog of it would be on the screen too
    bool ownsPopup;       // a popup on the screen that it owns
    bool ownsOpen;        // the same through a chain of owners, a dialog of it that is still hidden, or a menu of it
};

// True: the close waits for the window's own dialog. A disabled window alone says nothing about who disabled it: Cubase disables
// every window of its own thread under its progress window (project activation). Only what the window owns counts, and a window
// that is not on the screen may have its dialog hidden with it, so nothing can be ruled out there.
inline bool coreCloseWaits(const CloseState& s)
{
    const bool busy = !s.enabled && (!s.disabledByUs || s.ownsPopup);
    return busy && (s.ownsOpen || !s.onScreen);
}

} // namespace cucu::childview
