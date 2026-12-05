// Entry of the built-in settings UI module. Loaded by the core like a mod (shadow
// copy, file watcher), so rebuilding it updates Settings -> Mods without a Cubase
// restart: close and reopen the Settings window to see the new build.
#include <cstddef>
#include <cstring>
#include "modspage.h"
#include "skinui.h"
#include "ui.h"

namespace cucu::ui {

namespace {
const CuHost* g_host = nullptr;
const CuUiApi* g_api = nullptr;
}

const CuHost* host() { return g_host; }
const CuUiApi* api() { return g_api; }

bool zh()
{
    const char* l = g_host->uiLanguage ? g_host->uiLanguage() : "en";
    return l && !strcmp(l, "zh");
}

void post(std::function<void()> fn)
{
    // Dropped (and leaked) if this build is unloaded before it runs: that is the
    // loader's guarantee that no queued work reaches freed code.
    auto* f = new std::function<void()>(std::move(fn));
    g_host->postToUi(g_host, [](void* p) {
        auto* f = static_cast<std::function<void()>*>(p);
        (*f)();
        delete f;
    }, f);
}

} // namespace cucu::ui

extern "C" CU_EXPORT int CubaysModMain(const CuHost* h)
{
    using namespace cucu;
    // Require only the base fields this module unconditionally calls; optional later
    // additions (valueAddInt, modSetting*, refreshSettingsPage) are checked individually
    // with CU_HOST_HAS_FN / CU_UI_API_HAS so a newer ui.dll can hot-reload into an older core.
    if (!CU_HOST_HAS_FN(h, loaderApi)) return -1;
    ui::g_host = h;
    ui::g_api = static_cast<const CuUiApi*>(h->loaderApi(h, CU_UI_API_VERSION));
    if (!ui::g_api || ui::g_api->structSize < offsetof(CuUiApi, setSettingsPage) + sizeof(ui::g_api->setSettingsPage)) {
        UI_LOGE("loader UI api v%d unavailable - the Settings page falls back to the loader's own", CU_UI_API_VERSION);
        return -2;
    }
    skinui::setTextKey(h->skinText);
    modspage::start();
    return 0;
}

extern "C" CU_EXPORT void CubaysModExit()
{
    cucu::modspage::stop();
}
