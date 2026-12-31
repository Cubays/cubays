#pragma once
// Pure half of partContent and trackContent (service_arrange_content.cpp): what Cubase writes of an object as XML is taken
// apart into values with a path, and these are held against what a new object of the kind has. No Cubase; exercised by
// loader/selftest/service_arrange_content_selftest.cpp.
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cucu::service::arrange::logic {

// ---- the XML ----
// Elements as Cubase's archive writes them: member, list, item, obj, and values (int, float, string ...) with a `name`, a
// `value` or their text. Anything else is walked the same way, so that nothing in it goes unseen. Object ids are addresses
// and are left out; a second mention of an object is the value "ref".
//
// A path: "/Name" for each named element, ":Class" after an object's, "[]" for each item of a list, for example
// "/Node:MMidiPart/Events[]:MMidiNote/Data1". Numbered: "Events[2]", the third one.
class XmlValues {
public:
    // visit(const std::string& path, std::string_view value) for every value, object, list and member. False: the text is no
    // complete XML.
    template <class F> static bool walk(std::string_view xml, F&& visit, bool numbered = false)
    {
        struct Open { std::string_view tag; size_t pathLength; size_t textAt; bool objects; bool value; int items; };
        std::vector<Open> open;
        std::string path;
        bool sawRoot = false;
        size_t at = 0;
        while ((at = xml.find('<', at)) != std::string_view::npos) {
            const size_t end = tagEnd(xml, at + 1);
            if (end == std::string_view::npos) return false;
            std::string_view tag = xml.substr(at + 1, end - at - 1);
            if (tag.empty()) return false;
            if (tag[0] == '?' || tag[0] == '!') { at = end + 1; continue; }
            if (tag[0] == '/') {
                if (open.empty() || trimmed(tag.substr(1)) != open.back().tag) return false;
                const Open& o = open.back();
                if (o.value) visit(path, trimmed(xml.substr(o.textAt, at - o.textAt)));
                path.resize(o.pathLength);
                open.pop_back();
                at = end + 1;
                continue;
            }
            const bool closed = tag.back() == '/';
            if (closed) tag.remove_suffix(1);
            const size_t space = tag.find_first_of(" \t\r\n");
            const std::string_view kind = tag.substr(0, space);
            const std::string_view attributes = space == std::string_view::npos ? std::string_view() : tag.substr(space);
            if (open.empty() && sawRoot) return false;

            const size_t before = path.size();
            std::string_view name, cls, value, type;
            const bool hasValue = attribute(attributes, "value", value);
            attribute(attributes, "name", name);
            attribute(attributes, "class", cls);
            attribute(attributes, "type", type);
            const bool inList = !open.empty() && open.back().tag == "list";
            if (inList) ((path += '[') += numbered ? std::to_string(open.back().items++) : std::string()) += ']';
            if (!name.empty()) (path += '/') += name;
            if (!cls.empty()) (path += ':') += cls;

            const bool isObject = kind == "obj", container = isObject || kind == "member" || kind == "list" || !sawRoot;
            const bool ofObjects = kind == "list" && type == "obj";
            sawRoot = true;
            bool text = false;
            if (isObject) visit(path, std::string_view(cls.empty() ? "ref" : ""));
            else if (hasValue) visit(path, inList && open.back().objects ? std::string_view("ref") : value);
            else if (!path.empty() && (container || closed)) visit(path, std::string_view());
            else text = !container && kind != "item";
            if (closed) path.resize(before);
            else open.push_back({ kind, before, end + 1, ofObjects, text, 0 });
            at = end + 1;
        }
        return sawRoot && open.empty();
    }

private:
    static size_t tagEnd(std::string_view s, size_t at)   // a '>' in a quoted value does not end it
    {
        for (bool quoted = false; at < s.size(); ++at) {
            if (s[at] == '"') quoted = !quoted;
            else if (s[at] == '>' && !quoted) return at;
        }
        return std::string_view::npos;
    }
    static std::string_view trimmed(std::string_view s)
    {
        const size_t a = s.find_first_not_of(" \t\r\n");
        return a == std::string_view::npos ? std::string_view() : s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
    }
    static bool attribute(std::string_view all, std::string_view name, std::string_view& value)
    {
        for (size_t at = 0; at < all.size();) {
            const size_t eq = all.find("=\"", at);
            if (eq == std::string_view::npos) return false;
            const size_t end = all.find('"', eq + 2);
            if (end == std::string_view::npos) return false;
            if (trimmed(all.substr(at, eq - at)) == name) {
                value = all.substr(eq + 2, end - eq - 2);
                return true;
            }
            at = end + 1;
        }
        return false;
    }
};

// `*` stands for any number of characters.
inline bool matches(std::string_view pattern, std::string_view s)
{
    size_t p = 0, i = 0, star = std::string_view::npos, from = 0;
    while (i < s.size()) {
        if (p < pattern.size() && pattern[p] == '*') { star = p++; from = i; }
        else if (p < pattern.size() && pattern[p] == s[i]) { ++p; ++i; }
        else if (star != std::string_view::npos) { p = star + 1; i = ++from; }
        else return false;
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

// ---- a new object, to hold others against ----
class NewObject {
public:
    explicit NewObject(std::initializer_list<std::string_view> notLookedAt)
    {
        for (std::string_view p : notLookedAt) ignored_.emplace_back(p);
    }
    void ignore(std::string_view pattern) { ignored_.emplace_back(pattern); }
    void expect(std::string_view path, std::string_view value) { values_[std::string(path)].emplace(value); }
    // The same, but a new object may be without it.
    void allow(std::string_view path, std::string_view value) { expect(path, value); mayMiss_.emplace(path); }
    // What `xml` holds is new. `at`: the path of that object in the ones asked about later.
    bool learn(std::string_view xml, const std::string& at = {})
    {
        if (!at.empty()) expect(at, {});
        return XmlValues::walk(xml, [&](const std::string& path, std::string_view value) { expect(at + path, value); });
    }

    // The first thing in `xml` a new object does not have, or has with another value, or that is missing; empty: nothing.
    // False: it could not be read.
    bool firstOther(std::string_view xml, std::string& other) const
    {
        std::unordered_map<std::string, bool> ignoredPath;
        std::unordered_set<std::string> seen;
        std::string found;
        auto ignored = [&](const std::string& path) {
            auto [it, isNew] = ignoredPath.try_emplace(path, false);
            if (isNew)
                for (const std::string& p : ignored_)
                    if (matches(p, path)) { it->second = true; break; }
            return it->second;
        };
        const bool whole = XmlValues::walk(xml, [&](const std::string& path, std::string_view value) {
            seen.insert(path);
            if (!found.empty() || ignored(path)) return;
            const auto it = values_.find(path);
            if (it == values_.end()) found = path;
            else if (!it->second.contains(std::string(value))) ((found = path) += " = ") += value;
        });
        if (!whole) return false;
        if (found.empty())
            for (const auto& [path, values] : values_)
                // An item of a list may be missing: a part without a note is as new as one with some.
                if (path.find("[]") == std::string::npos && !mayMiss_.contains(path) && !seen.contains(path) && !ignored(path)) {
                    found = path + " is missing";
                    break;
                }
        other = std::move(found);
        return true;
    }

private:
    std::unordered_map<std::string, std::unordered_set<std::string>> values_;
    std::unordered_set<std::string> mayMiss_;
    std::vector<std::string> ignored_;
};

// How many objects `xml` has whose path ends with `end`; -1: it could not be read.
inline int32_t countOf(std::string_view xml, std::string_view end)
{
    int32_t n = 0;
    return XmlValues::walk(xml, [&](const std::string& path, std::string_view) { n += path.ends_with(end); }) ? n : -1;
}

// The end of a reason says more than its beginning: keeps the last `cap` bytes, at a code point boundary.
inline std::string tailOf(const std::string& s, size_t cap)
{
    if (s.size() <= cap || cap < 3) return s;
    size_t at = s.size() - (cap - 3);
    while (at < s.size() && (static_cast<unsigned char>(s[at]) & 0xC0u) == 0x80u) ++at;
    return "..." + s.substr(at);
}

// ---- shared copies ----
// CuArrPartContent.sharedPlaces. `found`: the parts on the tracks that show the content, `holders`: who holds it, in all
// (parts, and the undo history too). `versions`: a track has track versions, whose hidden ones may hold it.
inline int32_t sharedPlaces(int found, int64_t holders, bool versions)
{
    if (found < 1 || holders < found) return -1;
    if (!versions || holders == found) return found;
    return found > 1 ? 0 : -1;
}

} // namespace cucu::service::arrange::logic
