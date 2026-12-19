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

bool commandsWanted(bool enabled, bool compatible, bool apiTooNew) { return enabled && compatible && !apiTooNew; }

bool keyDeletionWaits(bool deleteKeys, bool applied) { return deleteKeys && !applied; }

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

std::string shadowToJson(const Shadow& s, const Marks* marks)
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
    j += first ? "}" : "\n  }";
    if (marks) {
        auto list = [&](const char* key, const std::set<std::string>& v) {
            if (v.empty()) return;
            j += std::string(",\n  \"") + key + "\": [";
            bool f = true;
            for (auto& n : v) { j += (f ? "\"" : ", \"") + n + "\""; f = false; }
            j += "]";
        };
        list("held", marks->held);
        list("forgotten", marks->forgotten);
        if (!marks->owner.empty()) {
            j += ",\n  \"owners\": {";
            bool f = true;
            for (auto& [n, o] : marks->owner) { j += (f ? "\n    \"" : ",\n    \"") + n + "\": \"" + o + "\""; f = false; }
            j += "\n  }";
        }
    }
    return j + "\n}\n";
}

bool shadowFromJson(const std::string& text, Shadow& out, Marks* marks)
{
    out.clear();
    if (marks) *marks = Marks{};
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
    if (marks) {
        for (auto& x : v["held"].a) if (!x.str().empty()) marks->held.insert(x.str());
        for (auto& x : v["forgotten"].a) if (!x.str().empty()) marks->forgotten.insert(x.str());
        const json::Value& o = v["owners"];
        if (o.kind == json::Value::Obj) for (auto& [n, id] : o.o) if (!id.str().empty()) marks->owner[n] = id.str();
    }
    return true;
}

bool chooseShadow(const std::string* mainText, const std::string* bakText, Shadow& out, Marks& marks, int* how)
{
    if (how) *how = 2;
    out.clear();
    marks = Marks{};
    if (!mainText) return true;                                   // no file: nothing kept yet
    if (shadowFromJson(*mainText, out, &marks)) { if (how) *how = 0; return true; }
    if (bakText && shadowFromJson(*bakText, out, &marks)) { if (how) *how = 1; return true; }
    out.clear();
    marks = Marks{};
    return false;                                                 // neither parses: start empty
}

std::vector<std::pair<std::string, uint32_t>> restorePlan(const Shadow& shadow, const std::set<std::string>& listed,
                                                          const std::set<std::string>& declared,
                                                          const std::set<std::string>* held)
{
    std::vector<std::pair<std::string, uint32_t>> r;
    for (auto& [name, keys] : shadow) {
        if (!declared.count(name)) continue;
        if (listed.count(name) && !(held && held->count(name))) continue;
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

std::set<std::string> capturable(const std::map<std::string, std::string>& modOfCommand, const std::set<std::string>& wantedMods,
                                 const std::set<std::string>* held)
{
    std::set<std::string> r;
    for (auto& [name, mod] : modOfCommand)
        if (wantedMods.count(mod) && !(held && held->count(name))) r.insert(name);
    return r;
}

std::set<std::string> namesOfMod(const std::string& modId, const Shadow& shadow, const Marks& marks,
                                 const std::map<std::string, std::string>& ownerOf)
{
    std::set<std::string> r;
    const std::string prefix = modId + ".";
    auto consider = [&](const std::string& name) {
        auto rec = marks.owner.find(name);
        if (rec != marks.owner.end()) { if (rec->second == modId) r.insert(name); return; }
        auto reg = ownerOf.find(name);
        if (reg != ownerOf.end() && !reg->second.empty()) { if (reg->second == modId) r.insert(name); return; }
        if (name.compare(0, prefix.size(), prefix) == 0) r.insert(name);
    };
    for (auto& [name, keys] : shadow) consider(name);
    for (auto& name : marks.held) consider(name);
    return r;
}

bool forgetCommands(Shadow& shadow, const std::set<std::string>& names)
{
    bool changed = false;
    for (auto& n : names) changed |= shadow.erase(n) > 0;
    return changed;
}

KeyVerdict keyVerdict(const std::string& owner, const std::string& commandName)
{
    if (owner.empty()) return KeyVerdict::Free;
    return owner == std::string(kCategory) + "/" + commandName ? KeyVerdict::Ours : KeyVerdict::Other;
}

namespace {
// The key names of Cubase's Key Commands dialog, by key index (byte 2 of a key value minus one). The index order is Cubase's own key
// table (a pointer array in the program's data, 77 entries); the text is what the dialog shows, read from the live dialog on
// Cubase 16.0.10 (a key was bound, the raw value read back from keycommands.json and the dialog's text compared): the table's own
// names differ for the arrows ("Left"), Page Up / Page Down and the numpad ("Num 5"). Entries marked (table) could not be bound in the
// dialog (it ignores the key) or were not tried: they keep the table's name.
const char* const kKeyNames[77] = {
    "Backspace", "Tab", "Clear" /*table*/, "Return", "Pause", "Esc", "Space", "Next" /*table*/, "End", "Home", "Left", "Up",
    "Right", "Down", "Page Up", "Page Down", "Select" /*table*/, "Print" /*table*/, "Enter" /*table*/, "Print Screen" /*table*/,
    "Insert", "Del", "Help", "Num 0", "Num 1", "Num 2", "Num 3", "Num 4", "Num 5", "Num 6", "Num 7", "Num 8", "Num 9", "Num *",
    "Num +", "Separator" /*table*/, "Num -", "Num .", "Num /", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11",
    "F12", "NumLock" /*table*/, "Scroll", "Shift", "Ctrl", "Alt", "Equals" /*table*/, "AppKey", "Play" /*table*/, "Stop" /*table*/,
    "Prev" /*table*/, "Next" /*table*/, "VolUp" /*table*/, "VolDown" /*table*/, "F13", "F14", "F15", "F16", "F17", "F18", "F19",
    "F20", "F21", "F22", "F23", "F24", "Super" /*table*/ };
} // namespace

std::string keyText(uint32_t raw)
{
    const unsigned low = raw & 0xFFFF, b2 = (raw >> 16) & 0xFF, mods = (raw >> 24) & 0xFF;
    std::string k;
    unsigned ch = 0;
    if (b2 >= 1 && b2 <= 77) k = kKeyNames[b2 - 1];
    else if (b2 > 0x4D) ch = b2 - 0x50;                // a letter or digit: the character + 0x50
    else if (b2 == 0) ch = low;                        // punctuation: byte 2 is 0 and the character is the low value
    if (ch) {
        if (ch >= 'a' && ch <= 'z') ch -= 0x20;
        if (ch >= 0x21 && ch <= 0x7E) k = std::string(1, (char)ch);
    }
    if (k.empty() || (mods & ~7u)) { char b[24]; snprintf(b, sizeof b, "key 0x%08X", raw); return b; }
    std::string t;
    if (mods & 4) t += "Ctrl+";
    if (mods & 2) t += "Alt+";
    if (mods & 1) t += "Shift+";
    return t + k;
}

ConflictText conflictText(const std::string& display, const std::string& key, bool zh)
{
    ConflictText t;
    if (zh) {
        t.title = "快捷键未恢复";
        t.lines = { display + "：快捷键 " + key + " 没有恢复", "这个键现在被另一个命令使用。" };
    } else {
        t.title = "Key not restored";
        t.lines = { display + ": " + key + " was not restored", "The key is now used by another command." };
    }
    return t;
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
