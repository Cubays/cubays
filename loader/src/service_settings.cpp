// Core service "cubays.exp.settings" v1 (sdk/include/cubays/service_settings.h): the options of a mod's live choices. The
// lists are kept by modsettings.cpp, the Settings > Mods page reads them through api.cpp.
#include <windows.h>
#include <string>
#include <vector>
#include <cubays/service_settings.h>
#include "modsettings.h"
#include "runtime.h"
#include "service_logic.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service {

namespace {

int svcSetOptions(const CuHost* self, const char* key, const CuSettingOption* options, int32_t count)
{
    if (!onUiThread()) return CU_SETTINGS_THREAD;
    if (!key || !*key) return CU_SETTINGS_BAD_ARG;
    std::string id;
    if (!liveHostId(self, id)) return CU_SETTINGS_STALE;
    if (!modsettings::takesOptions(id, key)) return CU_SETTINGS_UNKNOWN_KEY;
    std::vector<settinglist::Option> list;
    if (!settinglist::take(options, count, list)) return CU_SETTINGS_BAD_ARG;
    modsettings::setOptions(id, key, std::move(list));
    return CU_SETTINGS_OK;
}

const CuSettingsApi kTable = {
    CU_SETTINGS_API_VERSION, (uint32_t)sizeof(CuSettingsApi), 0, 0,
    svcSetOptions,
};

const void* init(std::string&) { return &kTable; }

} // namespace

extern const Desc kSettingsService = {
    CU_SVC_SETTINGS_NAME, CU_SETTINGS_API_VERSION, false, init, nullptr, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
