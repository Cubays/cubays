#include <windows.h>
#include <cubays/service_tab_light.h>
#include "runtime.h"
#include "service_logic.h"
#include "zonetab.h"

namespace cucu {
bool liveHostId(const CuHost*, std::string&);
namespace service {
namespace {
int setLight(const CuHost* self, const char* tab, int32_t light)
{
    if (!onUiThread()) return -2;
    if (!tab || !*tab || light < CU_LIGHT_NONE || light > CU_LIGHT_FAILED) return -1;
    std::string owner;
    if (!liveHostId(self, owner)) return -3;
    return zone::setLight(owner, tab, light) ? 0 : -4;
}
const CuTabLightApi table{ CU_TAB_LIGHT_API_VERSION, sizeof(CuTabLightApi), 0, 0, setLight };
const void* init(std::string&) { return &table; }
}
extern const Desc kTabLightService = {
    CU_SVC_TAB_LIGHT_NAME, CU_TAB_LIGHT_API_VERSION, false, init, nullptr, nullptr, nullptr, nullptr,
};
} // namespace service
} // namespace cucu
