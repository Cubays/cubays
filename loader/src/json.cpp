#include "json.h"
#include <charconv>
#include <cstdlib>

namespace cucu::json {

static const Value kNull;

const Value& Value::operator[](const std::string& k) const
{
    if (kind != Obj) return kNull;
    auto it = o.find(k);
    return it == o.end() ? kNull : it->second;
}

const Value& Value::operator[](size_t i) const
{
    return (kind == Arr && i < a.size()) ? a[i] : kNull;
}

namespace {
struct P {
    static constexpr int kMaxDepth = 64;
    const std::string& t; size_t i = 0; int depth = 0; std::string err;
    void ws() { while (i < t.size() && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r')) ++i; }
    bool fail(const char* m) { if (err.empty()) err = std::string(m) + " at offset " + std::to_string(i); return false; }

    static void utf8(std::string& o, unsigned cp)
    {
        if (cp < 0x80) o += (char)cp;
        else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
        else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
    }

    bool str(std::string& o)
    {
        if (t[i] != '"') return fail("expected string");
        ++i;
        while (i < t.size() && t[i] != '"') {
            char c = t[i++];
            if (c != '\\') { o += c; continue; }
            if (i >= t.size()) return fail("bad escape");
            char e = t[i++];
            switch (e) {
            case 'n': o += '\n'; break; case 't': o += '\t'; break; case 'r': o += '\r'; break;
            case 'b': o += '\b'; break; case 'f': o += '\f'; break;
            case 'u': {
                if (i + 4 > t.size()) return fail("bad \\u");
                unsigned cp = strtoul(t.substr(i, 4).c_str(), nullptr, 16); i += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= t.size() && t[i] == '\\' && t[i + 1] == 'u') {
                    unsigned lo = strtoul(t.substr(i + 2, 4).c_str(), nullptr, 16); i += 6;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                utf8(o, cp); break;
            }
            default: o += e;
            }
        }
        if (i >= t.size()) return fail("unterminated string");
        ++i; return true;
    }

    bool val(Value& v)
    {
        ws();
        if (i >= t.size()) return fail("unexpected end");
        char c = t[i];
        if (c == '{') {
            if (++depth > kMaxDepth) return fail("nesting too deep");
            v.kind = Value::Obj; ++i; ws();
            if (i < t.size() && t[i] == '}') { ++i; --depth; return true; }
            for (;;) {
                ws(); std::string k; if (!str(k)) { --depth; return false; }
                ws(); if (i >= t.size() || t[i] != ':') { --depth; return fail("expected ':'"); } ++i;
                if (!val(v.o[k])) { --depth; return false; }
                ws(); if (i < t.size() && t[i] == ',') { ++i; continue; }
                if (i < t.size() && t[i] == '}') { ++i; --depth; return true; }
                --depth; return fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            if (++depth > kMaxDepth) return fail("nesting too deep");
            v.kind = Value::Arr; ++i; ws();
            if (i < t.size() && t[i] == ']') { ++i; --depth; return true; }
            for (;;) {
                v.a.emplace_back(); if (!val(v.a.back())) { --depth; return false; }
                ws(); if (i < t.size() && t[i] == ',') { ++i; continue; }
                if (i < t.size() && t[i] == ']') { ++i; --depth; return true; }
                --depth; return fail("expected ',' or ']'");
            }
        }
        if (c == '"') { v.kind = Value::Str; return str(v.s); }
        if (!t.compare(i, 4, "true"))  { v.kind = Value::Bool; v.b = true;  i += 4; return true; }
        if (!t.compare(i, 5, "false")) { v.kind = Value::Bool; v.b = false; i += 5; return true; }
        if (!t.compare(i, 4, "null"))  { v.kind = Value::Null; i += 4; return true; }
        // locale-independent (a plugin may setlocale() to a comma-decimal locale)
        double d = 0;
        auto r = std::from_chars(t.data() + i, t.data() + t.size(), d);
        if (r.ec != std::errc() || r.ptr == t.data() + i) return fail("bad value");
        v.kind = Value::Num; v.n = d; i = r.ptr - t.data(); return true;
    }
};
} // namespace

bool parse(const std::string& text, Value& out, std::string& err)
{
    P p{ text };
    size_t skip = (text.size() >= 3 && (unsigned char)text[0] == 0xEF) ? 3 : 0; // BOM
    p.i = skip;
    out = Value{};
    bool ok = p.val(out);
    if (ok) { p.ws(); if (p.i != text.size()) ok = p.fail("trailing data"); }
    err = p.err;
    return ok;
}

void textPair(const Value& v, std::string& en, std::string& zh)
{
    if (v.kind == Value::Str) { en = v.s; return; }
    if (v.kind != Value::Obj) return;
    en = v["en"].str();
    zh = v["zh"].str();
}

} // namespace cucu::json
