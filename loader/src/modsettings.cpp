#include <windows.h>
#include <algorithm>
#include <map>
#include <vector>
#include "cubase.h"
#include "mods.h"
#include "modsettings.h"
#include "runtime.h"
#include "settings.h"

namespace cucu::modsettings {

namespace {

struct Sub {
    int token = 0;
    std::string owner;
    HMODULE module = nullptr;
    CuSettingChangedFn fn = nullptr;
    void* user = nullptr;
};

std::vector<Sub> g_subs;
int g_nextSubToken = 1;
settinglist::Presses g_presses;
std::map<std::string, std::map<std::string, std::vector<settinglist::Option>>> g_options;     // mod id -> key -> options

bool subAlive(int token, HMODULE expectedMod)
{
    for (const auto& s : g_subs)
        if (s.token == token && s.module == expectedMod) return true;
    return false;
}

} // namespace

std::string sanitizeText(const std::string& in, size_t maxBytes)
{
    std::string clean;
    clean.reserve(std::min(in.size(), maxBytes));
    for (unsigned char c : in) {
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') continue;
        clean.push_back((char)c);
    }
    if (clean.size() <= maxBytes) return clean;
    size_t cut = maxBytes;
    while (cut > 0 && ((unsigned char)clean[cut] & 0xC0) == 0x80) --cut;
    clean.resize(cut);
    return clean;
}

void notify(const std::string& modId, const std::string& key)
{
    ModInfo* m = findMod(modId);
    if (!m || !m->module) return;
    HMODULE ownerMod = m->module;
    std::vector<Sub> targets;
    for (const auto& s : g_subs) {
        if (s.owner == modId && s.module == ownerMod && s.fn) targets.push_back(s);
    }
    for (const auto& s : targets) {
        int tok = s.token;
        CuSettingChangedFn fn = s.fn;
        void* user = s.user;
        postToUi([tok, ownerMod, fn, user, key, modId] {
            if (!subAlive(tok, ownerMod)) return;
            callMod(modId, "setting changed", [&] { fn(user, key.c_str()); });
        }, ownerMod);
    }
}

bool press(const std::string& modId, const std::string& key)
{
    ModInfo* m = findMod(modId);
    if (!m || !m->module) return false;
    HMODULE ownerMod = m->module;
    std::vector<Sub> targets;
    for (const auto& s : g_subs)
        if (s.owner == modId && s.module == ownerMod && s.fn) targets.push_back(s);
    if (targets.empty()) return false;
    return settinglist::pressOnce(g_presses, modId, ownerMod, [ownerMod](auto task) { postToUi(std::move(task), ownerMod); },
                                  [targets, ownerMod, key, modId] {
        for (const auto& s : targets)
            if (subAlive(s.token, ownerMod)) callMod(modId, "settings button", [&] { s.fn(s.user, key.c_str()); });
    });
}

void setOptions(const std::string& modId, const std::string& key, std::vector<settinglist::Option> list)
{
    for (auto& o : list) o.label = sanitizeText(o.label, 256);
    auto& have = g_options[modId][key];
    if (have == list) return;
    have = std::move(list);
    postToUi([] { settings::syncPage(); });
}

const std::vector<settinglist::Option>& options(const std::string& modId, const std::string& key)
{
    return g_options[modId][key];
}

int subscribe(const std::string& owner, void* module, CuSettingChangedFn fn, void* user)
{
    if (owner.empty() || !module || !fn) return 0;
    int tok = g_nextSubToken++;
    g_subs.push_back({ tok, owner, static_cast<HMODULE>(module), fn, user });
    return tok;
}

void unsubscribe(int token)
{
    if (token <= 0) return;
    g_subs.erase(std::remove_if(g_subs.begin(), g_subs.end(),
                                [&](const Sub& s) { return s.token == token; }),
                 g_subs.end());
}

void unsubscribeOwner(const std::string& owner)
{
    g_presses.forget(owner);
    g_subs.erase(std::remove_if(g_subs.begin(), g_subs.end(),
                                [&](const Sub& s) { return s.owner == owner; }),
                 g_subs.end());
}

} // namespace cucu::modsettings
