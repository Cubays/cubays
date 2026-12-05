#pragma once
// Minimal JSON reader for mod manifests (objects, arrays, strings, numbers, bools, null).
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cucu::json {

struct Value {
    enum Kind { Null, Bool, Num, Str, Arr, Obj } kind = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Value> a;
    std::map<std::string, Value> o;

    const Value& operator[](const std::string& k) const;
    const Value& operator[](size_t i) const;
    std::string str(const std::string& def = {}) const { return kind == Str ? s : def; }
    bool boolean(bool def = false) const { return kind == Bool ? b : def; }
    double num(double def = 0) const { return kind == Num ? n : def; }
    bool isNull() const { return kind == Null; }
    size_t size() const { return kind == Arr ? a.size() : kind == Obj ? o.size() : 0; }
};

// Returns false and fills err on malformed input.
bool parse(const std::string& text, Value& out, std::string& err);

// Localized text: {"en": "...", "zh": "..."}; a plain string counts as English.
void textPair(const Value& v, std::string& en, std::string& zh);

} // namespace cucu::json
