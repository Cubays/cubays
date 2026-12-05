#pragma once
// Built-in settings UI module: what it gets from the loader.
#include <functional>
#include <cubays/cubays.h>
#include "uiapi.h"

namespace cucu::ui {

const CuHost* host();          // this load's host table (mod SDK)
const CuUiApi* api();          // loader-internal table (mod list, actions, Settings page)
bool zh();                     // Cubase shows Chinese and our text can follow
inline const char* tr(const char* zhText, const char* enText) { return zh() ? zhText : enText; }
void post(std::function<void()> fn);   // run on the UI thread after the current callback

} // namespace cucu::ui

#define UI_LOG(lvl, ...) ::cucu::ui::host()->log(::cucu::ui::host(), lvl, __VA_ARGS__)
#define UI_LOGI(...) UI_LOG(CU_LOG_INFO, __VA_ARGS__)
#define UI_LOGW(...) UI_LOG(CU_LOG_WARN, __VA_ARGS__)
#define UI_LOGE(...) UI_LOG(CU_LOG_ERROR, __VA_ARGS__)
