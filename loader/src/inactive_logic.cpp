#include "inactive_logic.h"
#include "symbols_logic.h"

namespace cucu::inactive {

bool applies(const std::string& running, const std::string& supported)
{
    if (running.empty() || supported.empty()) return false;
    return !sym::logic::sameBuild(running, supported);
}

Text text(bool zh, const std::string& running, const std::string& supported)
{
    Text t;
    if (zh) {
        t.title = "Cubays 未启用";
        t.lines = { "当前 Cubase 版本不受支持，Cubays 未启用，所有 Mod 都不会运行。",
                    "此版本的 Cubays 支持 Cubase " + supported + "；你正在使用 " + running + "。",
                    "等 Cubays 推出适配你这个 Cubase 的版本后再更新。",
                    "或改用此版本支持的 Cubase 版本。" };
    } else {
        t.title = "Cubays is inactive";
        t.lines = { "Cubays is off on this Cubase build, so no mods run.",
                    "This Cubays version supports Cubase " + supported + "; you have " + running + ".",
                    "Update Cubays when a version for your Cubase is out.",
                    "Or switch to the Cubase build this version supports." };
    }
    return t;
}

} // namespace cucu::inactive
