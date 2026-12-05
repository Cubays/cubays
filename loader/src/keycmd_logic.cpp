#include "keycmd_logic.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "json.h"

namespace cucu::keycmd {

bool validId(const std::string& id)
{
    if (id.empty() || id.size() > 64) return false;
    for (unsigned char c : id) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                  c == '-';
        if (!ok) return false;
    }
    return true;
}

std::string commandName(const std::string& modId, const std::string& cmdId) { return modId + "." + cmdId; }

std::string displayText(const std::string& modName, const std::string& labelEn, const std::string& labelZh, bool zh)
{
    const std::string& label = (zh && !labelZh.empty()) ? labelZh : (labelEn.empty() ? labelZh : labelEn);
    return modName + " - " + label;
}

namespace {

std::string attr(const std::string& tag, const char* name)
{
    std::string key = std::string(" ") + name + "=\"";
    size_t p = tag.find(key);
    if (p == std::string::npos) return {};
    p += key.size();
    size_t e = tag.find('"', p);
    if (e == std::string::npos) return {};
    std::string v = tag.substr(p, e - p), out;
    for (size_t i = 0; i < v.size(); ++i) {                 // the five XML entities (names are ASCII anyway)
        if (v[i] != '&') { out += v[i]; continue; }
        static const struct { const char* ent; char ch; } kEnt[] = {
            { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&apos;", '\'' } };
        bool done = false;
        for (auto& k : kEnt) {
            size_t n = strlen(k.ent);
            if (v.compare(i, n, k.ent) == 0) { out += k.ch; i += n - 1; done = true; break; }
        }
        if (!done) out += v[i];
    }
    return out;
}

} // namespace

std::set<std::string> listedCommands(const std::string& xml, const std::string& category, bool* ok)
{
    // Structure written by Cubase (0x3682540): KeyCommands / list Categories / item { string Name, list Commands /
    // item { string Name, string Key | list Key } } , then list Macros. Only element nesting matters here.
    std::set<std::string> out;
    std::vector<std::string> stack;     // "list:<name>" or "item"
    std::string currentCat;
    bool sawRoot = false;
    size_t p = 0;
    while ((p = xml.find('<', p)) != std::string::npos) {
        size_t e = xml.find('>', p);
        if (e == std::string::npos) break;
        std::string tag = xml.substr(p, e - p + 1);
        p = e + 1;
        if (tag.size() < 3 || tag[1] == '?' || tag[1] == '!') continue;
        bool closing = tag[1] == '/';
        bool selfClosing = tag[tag.size() - 2] == '/';
        size_t ns = closing ? 2 : 1, ne = ns;
        while (ne < tag.size() && tag[ne] != ' ' && tag[ne] != '>' && tag[ne] != '/' && tag[ne] != '\t' &&
               tag[ne] != '\r' && tag[ne] != '\n')
            ++ne;
        std::string el = tag.substr(ns, ne - ns);
        if (el == "KeyCommands") { sawRoot = true; continue; }
        if (closing) {
            if ((el == "list" || el == "item") && !stack.empty()) {
                if (el == "item" && stack.size() == 2 && stack[0] == "list:Categories") currentCat.clear();
                stack.pop_back();
            }
            continue;
        }
        if (el == "list") {
            if (!selfClosing) stack.push_back("list:" + attr(tag, "name"));
            continue;
        }
        if (el == "item") {
            if (!selfClosing) stack.push_back("item");
            continue;
        }
        if (el == "string" && attr(tag, "name") == "Name") {
            // depth 2: [Categories, item] -> category name; depth 4: [Categories, item, Commands, item] -> command
            if (stack.size() == 2 && stack[0] == "list:Categories" && stack[1] == "item") currentCat = attr(tag, "value");
            else if (stack.size() == 4 && stack[0] == "list:Categories" && stack[2] == "list:Commands" &&
                     stack[3] == "item" && currentCat == category)
                out.insert(attr(tag, "value"));
        }
    }
    if (ok) *ok = sawRoot;
    return out;
}

std::string shadowToJson(const Shadow& s)
{
    std::string j = "{\n  \"version\": 1,\n  \"bindings\": {";
    bool first = true;
    for (auto& [name, keys] : s) {
        j += first ? "\n    \"" : ",\n    \"";
        first = false;
        j += name + "\": [";                                  // names are validId() ASCII: no escaping needed
        for (size_t i = 0; i < keys.size(); ++i) {
            char b[16];
            snprintf(b, sizeof b, "%s\"%08X\"", i ? ", " : "", keys[i]);
            j += b;
        }
        j += "]";
    }
    j += first ? "}\n}\n" : "\n  }\n}\n";
    return j;
}

bool shadowFromJson(const std::string& text, Shadow& out)
{
    out.clear();
    json::Value v;
    std::string err;
    if (!json::parse(text, v, err) || v.kind != json::Value::Obj) return false;
    const json::Value& b = v["bindings"];
    if (b.kind != json::Value::Obj) return false;
    for (auto& [name, keys] : b.o) {
        std::vector<uint32_t> ks;
        for (auto& k : keys.a) {
            std::string s = k.str();
            if (s.empty()) continue;
            char* end = nullptr;
            unsigned long x = strtoul(s.c_str(), &end, 16);
            if (end && !*end && x) ks.push_back((uint32_t)x);
        }
        out[name] = ks;
    }
    return true;
}

std::vector<std::pair<std::string, uint32_t>> restorePlan(const Shadow& shadow, const std::set<std::string>& listed,
                                                          const std::set<std::string>& declared)
{
    std::vector<std::pair<std::string, uint32_t>> r;
    for (auto& [name, keys] : shadow) {
        if (!declared.count(name) || listed.count(name)) continue;
        for (uint32_t k : keys) r.emplace_back(name, k);
    }
    return r;
}

bool mergeLive(Shadow& shadow, const std::set<std::string>& declared,
               const std::map<std::string, std::vector<uint32_t>>& live, bool keepBound)
{
    bool changed = false;
    for (auto& name : declared) {
        auto it = live.find(name);
        std::vector<uint32_t> keys = it == live.end() ? std::vector<uint32_t>{} : it->second;
        auto sit = shadow.find(name);
        if (sit == shadow.end()) {
            if (keys.empty()) continue;                    // never bound: nothing worth recording
            shadow[name] = keys;
            changed = true;
        } else if (keepBound && keys.empty()) {
            continue;
        } else if (sit->second != keys) {
            sit->second = keys;
            changed = true;
        }
    }
    return changed;
}

namespace {
constexpr unsigned kKeyDown = 0x0100, kKeyUp = 0x0101, kSysKeyDown = 0x0104, kSysKeyUp = 0x0105;
bool isKeyDown(unsigned m) { return m == kKeyDown || m == kSysKeyDown; }
bool isRepeat(intptr_t lParam) { return (lParam & (intptr_t(1) << 30)) != 0; }   // the key was already down
} // namespace

void observe(KeyState& k, unsigned msg, uintptr_t wParam, intptr_t lParam)
{
    k.msg = msg;
    k.lParam = lParam;
    ++k.serial;
    if (isKeyDown(msg) && !isRepeat(lParam)) {
        ++k.press;
        k.downVk = wParam;
        k.down = true;
    } else if ((msg == kKeyUp || msg == kSysKeyUp) && wParam == k.downVk) {
        k.down = false;
    }
}

bool shouldFire(const KeyState& k, FireState& f, bool held)
{
    if (isKeyDown(k.msg)) {
        if (isRepeat(k.lParam)) return false;
        if (k.serial == f.serial) return false;                    // this message already fired
        f.serial = k.serial;
        f.press = k.press;
        return true;
    }
    if (k.down && held) {                                          // posted action while the key is held
        if (f.press == k.press) return false;
        f.press = k.press;
    }
    return true;
}

} // namespace cucu::keycmd
