#pragma once
// What the rest of the core may ask the service cubays.exp.popup (service_popup.cpp). UI thread.

struct HWND__;

namespace cucu::service::popup {

// `window` is a popup of a mod: when it holds the mouse, a value is dragged in it, and Cubase itself holds nothing.
bool isPopup(HWND__* window);

} // namespace cucu::service::popup
