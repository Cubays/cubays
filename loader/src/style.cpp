#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>
#include "cubase.h"
#include "json.h"
#include "log.h"
#include "style.h"

#include "miniz.h"

namespace cucu::style {

namespace {

// Fallback palette: Cubase 16.0.5's default dark theme as measured in its Modulators zone, Inspector
// and Settings (scene 38/40/41, dark mode, contrast 0.5). Used while
// the live scene cannot be read; skin-bound roles take the skin's value in load().
CuColor g_fallback[CU_COL_COUNT] = {
    0xFF262829, // BACKGROUND         38,40,41
    0xFF1B1C1D, // PANEL              27,28,29
    0xFF131414, // PANEL_HEADER       19,20,20
    0xFF191A1B, // PANEL_BORDER       25,26,27
    0xFF303233, // ROW_HOVER          48,50,51
    0xFF1D1E1F, // FIELD              29,30,31
    0xFFD2D2D2, // TEXT               210
    0xFF7D7E7F, // TEXT_DIM           125,126,127
    0xFF656767, // TEXT_DISABLED      101,103,103
    0xFF59B9FF, // ACCENT             (sequencer.active)
    0xFFF2E291, // BYPASS             (sequencer.bypass)
    0xFFF2973D, // WARNING            (sequencer.warning)
    0xFF3D3E3F, // KNOB_TRACK         61,62,63
    0xFF59B9FF, // KNOB_VALUE         (sequencer.active)
    0xFF0CABA6, // MODULATION         (sequencer.modulation)
    0xFFF4F4F4, // SCROLLBAR          244 at opacity 1 (measured 100,101,102 = faded to 0.3 over the zone)
    0xFF3D3E3F, // BUTTON             61,62,63
    0xFF535455, // BUTTON_BORDER      83,84,85
    0xFF5C5D5E, // DIVIDER            92,93,94
    0xFF464849, // BUTTON_ZONE        70,72,73
    0xFF141516, // FIELD_DEEP         20,21,22
    0xFF101111, // BANNER_EDGE        16,17,17
    0xFF676869, // SELECTION          103,104,105
    0xFF7D7E7F, // SELECTION_BORDER   125,126,127
    0xFF3B3D3E, // POPUP_BORDER       59,61,62
    0xFFD8D8D9, // GLYPH              216,216,217
    0xFF5C5D5E, // SCROLLBAR_TRACK    92,93,94 at opacity 1 (measured 54,56,57 = faded to 0.3)
    0xFFF4F4F4, // SCROLLBAR_THUMB_HI 244
    0xFF171819, // KNOB_PLATE         23,24,25
    0xFF374849, // KNOB_FACE          55,72,73
};
CuColor g_roles[CU_COL_COUNT];          // what color() returns: live scene or fallback, then style.json
bool    g_hasOverride[CU_COL_COUNT];
CuColor g_override[CU_COL_COUNT];       // style.json "colors"

const char* kRoleNames[CU_COL_COUNT] = {
    "background", "panel", "panelHeader", "panelBorder", "rowHover", "field", "text", "textDim",
    "textDisabled", "accent", "bypass", "warning", "knobTrack", "knobValue", "modulation", "scrollbar",
    "button", "buttonBorder", "divider", "buttonZone", "fieldDeep", "bannerEdge", "selection",
    "selectionBorder", "popupBorder", "glyph", "scrollbarTrack", "scrollbarThumbHi", "knobPlate", "knobFace",
};

// role <- skin colour name (when present in the skin)
const std::pair<CuColorRole, const char*> kSkinBound[] = {
    { CU_COL_ACCENT, "sequencer.active" },
    { CU_COL_BYPASS, "sequencer.bypass" },
    { CU_COL_WARNING, "sequencer.warning" },
    { CU_COL_KNOB_VALUE, "sequencer.active" },
    { CU_COL_MODULATION, "sequencer.modulation" },
};

// How a role follows the live AppUI scene (Settings > Appearance), theme-colors.md section 2:
//  Scene: Cubase's own colour for a scene offset: `pct` percent from the scene colour towards fg (+) or
//         bg (-), shaped by the contrast. `id` is the Cubase role with that offset; when Cubase's offset
//         table was read, the offset comes from there.
//  Over:  a control painted over role `of` (computed earlier, of < this role): `pct` percent of fg (+) or
//         bg (-) with 8-bit alpha, the way Cubase paints controls on a card (reference rule 3).
//  Skin / Fixed: not scene-bound (skin sequencer.* colour / measured value).
enum class Src : uint8_t { Scene, Over, Skin, Fixed };
struct RoleDef { Src src; int pct; int id; CuColorRole of; };
const RoleDef kDefs[CU_COL_COUNT] = {
    { Src::Scene,   0, 0x0B },                       // BACKGROUND         PopupPaletteFrame body
    { Src::Scene, -30, 0x8F },                       // PANEL
    { Src::Over,  -30,   -1, CU_COL_PANEL },         // PANEL_HEADER       name banner
    { Src::Scene, -35, 0xAB },                       // PANEL_BORDER
    { Src::Scene,   5, 0x34 },                       // ROW_HOVER
    { Src::Scene, -25, 0x03 },                       // FIELD              PopupFrame fill
    { Src::Over,   80,   -1, CU_COL_FIELD },         // TEXT               text = surface + 80 % (on a field)
    { Src::Scene,  40, 0x10 },                       // TEXT_DIM
    { Src::Scene,  29,   -1 },                       // TEXT_DISABLED      no Cubase role at +29
    { Src::Skin },                                   // ACCENT
    { Src::Skin },                                   // BYPASS
    { Src::Skin },                                   // WARNING
    { Src::Over,   15,   -1, CU_COL_PANEL },         // KNOB_TRACK
    { Src::Skin },                                   // KNOB_VALUE
    { Src::Skin },                                   // MODULATION
    { Src::Scene,  95, 0x19 },                       // SCROLLBAR
    { Src::Over,   15,   -1, CU_COL_PANEL },         // BUTTON
    { Src::Over,   25,   -1, CU_COL_PANEL },         // BUTTON_BORDER
    { Src::Scene,  25, 0x04 },                       // DIVIDER            PopupFrame frame
    { Src::Scene,  15, 0x17 },                       // BUTTON_ZONE
    { Src::Over,  -25,   -1, CU_COL_PANEL },         // FIELD_DEEP
    { Src::Over,  -40,   -1, CU_COL_PANEL },         // BANNER_EDGE
    { Src::Scene,  30, 0x0A },                       // SELECTION
    { Src::Scene,  40, 0x10 },                       // SELECTION_BORDER
    { Src::Scene,  10, 0x0D },                       // POPUP_BORDER
    { Src::Over,   80,   -1, CU_COL_BUTTON },        // GLYPH              glyph = button + 80 %
    { Src::Scene,  25, 0x04 },                       // SCROLLBAR_TRACK
    { Src::Scene,  95, 0x19 },                       // SCROLLBAR_THUMB_HI
    { Src::Scene, -40, 0xB2 },                       // KNOB_PLATE
    { Src::Fixed },                                  // KNOB_FACE          teal-tinted, not an offset
};

Font g_fonts[CU_FONT_COUNT] = {
    { L"Segoe UI", 12, false },     // label
    { L"Segoe UI", 11, false },     // smalllabel
    { L"Segoe UI", 11, true },      // data
    { L"Segoe UI", 13, false },     // largelabel
    { L"Steinberg Icons", 14, false },
    { L"Segoe UI", 13, true },      // banner (no skin font: Cubase's text-banner draws 13 bold)
};

std::vector<void (*)()> g_changeListeners;
int  g_sceneStatus = 0;             // 1 live, 0 fallback, -1 fallback and "not available" logged
cb::SceneState g_scene;             // last state the live roles were computed from

// ink over base with an 8-bit alpha, per channel rounded (Cubase 0x37067A0; same result in integers)
CuColor mix(CuColor base, CuColor ink, int alpha)
{
    if (alpha <= 0) return base | 0xFF000000u;
    if (alpha >= 255) return ink | 0xFF000000u;
    const uint32_t k = (uint32_t)alpha;
    CuColor o = 0xFF000000u;
    for (int s = 0; s < 24; s += 8) {
        uint32_t x = ((ink >> s) & 0xFFu) * k + ((base >> s) & 0xFFu) * (255u - k);
        o |= ((2u * x + 255u) / 510u) << s;
    }
    return o;
}

// Cubase's scene colour for offset o (Algorithm::compute 0x37347A0 with the contrast curve 0x3734D50)
CuColor sceneMix(CuColor base, int o, const cb::SceneState& s)
{
    double t = std::min(std::abs(o) / 100.0, 1.0);
    double c = std::clamp(1.0 - s.contrast, 0.0, 1.0), d = c - 0.5;
    if (std::fabs(d) > 2.220446049250313e-16) {
        double e = std::fabs(d) * 2 * 3.0 + 1;
        t = d < 0 ? 1 - std::pow(1 - t, e) : std::pow(t, e);
    }
    return mix(base, o > 0 ? s.fg : s.bg, (int)(t * 255.0));
}

void applyOverrides()
{
    for (int i = 0; i < CU_COL_COUNT; ++i)
        if (g_hasOverride[i]) g_roles[i] = g_override[i];
}

void computeLive(const cb::SceneState& s)
{
    int n = 0;
    const int8_t* table = cb::sceneRoleOffsets(&n);
    static bool checked = false;
    for (int i = 0; i < CU_COL_COUNT; ++i) {
        const RoleDef& d = kDefs[i];
        switch (d.src) {
        case Src::Scene: {
            int o = (table && d.id >= 0 && d.id < n) ? table[d.id] : d.pct;
            if (!checked && o != d.pct) CU_LOGW("style: Cubase role %02X has offset %d, built in %d (%s)", d.id, o, d.pct, kRoleNames[i]);
            g_roles[i] = sceneMix(s.base, o, s);
            break;
        }
        case Src::Over:
            g_roles[i] = mix(g_roles[d.of], d.pct > 0 ? s.fg : s.bg, std::abs(d.pct) * 255 / 100);
            break;
        default:
            g_roles[i] = g_fallback[i];
        }
    }
    checked = true;
    applyOverrides();
}

void useFallback()
{
    memcpy(g_roles, g_fallback, sizeof g_roles);
    applyOverrides();
}

std::map<std::string, CuColor>  g_skinColors;
std::map<std::string, uint32_t> g_glyphs;
std::wstring g_cubaseDirOverride;
std::wstring g_cubaseDir;
bool g_nativePage = true;
bool g_devMode = false;
std::wstring g_srfPath;     // skin.srf read once per load()
std::string  g_srfData;

uint64_t rd64(const std::string& d, size_t p) { uint64_t v; memcpy(&v, d.data() + p, 8); return v; }
uint32_t rd32(const std::string& d, size_t p) { uint32_t v; memcpy(&v, d.data() + p, 4); return v; }

CuColor hsv(double h, double s, double v)
{
    s /= 100.0; v /= 100.0;
    double c = v * s, x = c * (1 - std::fabs(std::fmod(h / 60.0, 2) - 1)), m = v - c, r = 0, g = 0, b = 0;
    if (h < 60) { r = c; g = x; } else if (h < 120) { r = x; g = c; } else if (h < 180) { g = c; b = x; }
    else if (h < 240) { g = x; b = c; } else if (h < 300) { r = x; b = c; } else { r = c; b = x; }
    auto q = [&](double t) { return (uint32_t)std::lround((t + m) * 255.0); };
    return 0xFF000000u | (q(r) << 16) | (q(g) << 8) | q(b);
}

bool parseColor(std::string s, CuColor& out)
{
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    if (s.empty()) return false;
    if (s[0] == '$') {
        double h = 0, sat = 0, val = 0;
        if (sscanf_s(s.c_str() + 1, "%lf ,%lf ,%lf", &h, &sat, &val) == 3) { out = hsv(h, sat, val); return true; }
        return false;
    }
    if (s[0] == '#') {
        unsigned v = strtoul(s.c_str() + 1, nullptr, 16);
        out = s.size() > 7 ? v : (0xFF000000u | v);
        return true;
    }
    static const std::map<std::string, CuColor> named = {
        { "black", 0xFF000000 }, { "white", 0xFFFFFFFF }, { "red", 0xFFFF0000 },
        { "green", 0xFF00FF00 }, { "blue", 0xFF0000FF }, { "transparent", 0 } };
    auto it = named.find(s);
    if (it != named.end()) { out = it->second; return true; }
    return false;
}

std::string attr(const std::string& tag, const char* name)
{
    std::string key = std::string(name) + "=\"";
    size_t p = tag.find(key);
    if (p == std::string::npos) return {};
    p += key.size();
    size_t e = tag.find('"', p);
    return e == std::string::npos ? std::string() : tag.substr(p, e - p);
}

void scanTags(const std::string& xml, const char* tagName, void (*fn)(const std::string&))
{
    std::string open = std::string("<") + tagName + " ";
    for (size_t p = xml.find(open); p != std::string::npos; p = xml.find(open, p + 1)) {
        size_t e = xml.find('>', p);
        if (e == std::string::npos) break;
        fn(xml.substr(p, e - p));
    }
}

// Skin <font> definitions sit in <variant condition="..."> blocks (WINDOWS / MAC, ASIAN_FONTS with
// CHINESE / JAPANESE / KOREAN_FONTS, NOT ...). Cubase defines them from its UI language index (0x1D3F5C3,
// cb::uiLanguage): the language set in Cubase, the Windows UI language only when none was set.
std::string g_fontXml;              // skin.xml <scheme>, evaluated on first use (Cubase's language is set by then)
float g_fontScale = 1.0f;           // style.json "fontScale"
bool  g_fontsReady = false;
int   g_lang = -1;                  // Cubase language index: 3 ja, 9 zh, 0x11 ko

bool fontCondition(std::string c)
{
    bool neg = c.compare(0, 4, "NOT ") == 0;
    if (neg) c.erase(0, 4);
    bool v = c == "WINDOWS" ? true
           : c == "ASIAN_FONTS" ? (g_lang == 3 || g_lang == 9 || g_lang == 0x11)
           : c == "CHINESE_FONTS" ? g_lang == 9
           : c == "JAPANESE_FONTS" ? g_lang == 3
           : c == "KOREAN_FONTS" ? g_lang == 0x11
           : false;                 // MAC and anything unknown
    return neg ? !v : v;
}

void scanFonts(const std::string& xml)
{
    size_t p = 0, end = xml.size();
    std::vector<bool> stack;        // condition of every open <variant>
    bool seen[CU_FONT_COUNT] = {};
    while ((p = xml.find('<', p + 1)) < end) {
        size_t e = xml.find('>', p);
        if (e == std::string::npos) break;
        std::string t = xml.substr(p, e - p);
        if (t.compare(0, 9, "</variant") == 0) { if (!stack.empty()) stack.pop_back(); continue; }
        if (t.compare(0, 9, "<variant ") == 0) {
            if (t.back() != '/') stack.push_back(fontCondition(attr(t, "condition")));
            continue;
        }
        if (t.compare(0, 6, "<font ") != 0) continue;
        bool on = true;
        for (bool b : stack) on = on && b;
        std::string n = attr(t, "name"), face = attr(t, "face"), size = attr(t, "size");
        int role = n == "label" ? CU_FONT_LABEL : n == "smalllabel" ? CU_FONT_SMALL
                 : n == "data" ? CU_FONT_DATA : n == "largelabel" ? CU_FONT_TITLE : -1;
        if (!on || role < 0 || face.empty() || seen[role]) continue;
        seen[role] = true;
        bool bold = attr(t, "style").find("bold") != std::string::npos;
        g_fonts[role] = Font{ widen(face), (float)atof(size.c_str()), bold };
    }
}

void evaluateFonts()
{
    g_fontsReady = true;
    g_lang = cb::uiLanguage();
    if (g_lang < 0) {               // not mapped: Cubase's default, the Windows UI language
        LANGID l = PRIMARYLANGID(GetUserDefaultUILanguage());
        g_lang = l == LANG_JAPANESE ? 3 : l == LANG_CHINESE ? 9 : l == LANG_KOREAN ? 0x11 : 0;
        CU_LOGI("style: fonts for Windows UI language (index %d)", g_lang);
    } else CU_LOGI("style: fonts for Cubase UI language %d", g_lang);
    if (!g_fontXml.empty()) scanFonts(g_fontXml);
    std::string().swap(g_fontXml);
    for (auto& f : g_fonts) f.size *= g_fontScale;
}

} // namespace

namespace {

bool srfWalk(const std::string& d,
             const std::function<bool(const std::string& full, uint64_t off, uint64_t cs, uint64_t sz)>& onFile)
{
    const size_t L = d.size();
    if (L < 64 || d.compare(L - 4, 4, "SRF3") != 0) return false;
    uint32_t dirSize = rd32(d, L - 16);
    if (dirSize + 48 > L) return false;
    size_t pos = L - 48 - dirSize, end = L - 48;
    std::vector<std::string> stack;
    while (pos + 4 <= end) {
        uint32_t t = rd32(d, pos);
        uint64_t off = 0, cs = 0, sz = 0;
        if (t == 0x0e)      { off = rd64(d, pos + 4); cs = rd64(d, pos + 12); sz = rd64(d, pos + 20); pos += 28; }
        else if (t == 0x0a) { off = rd64(d, pos + 4); sz = rd64(d, pos + 12); cs = sz; pos += 20; }
        else if (t == 0x09) { pos += 20; }
        else return false;
        size_t z = d.find('\0', pos);
        if (z == std::string::npos) return false;
        std::string name = d.substr(pos, z - pos);
        pos = z + 1;
        if (t == 0x09) { if (name == "..") { if (!stack.empty()) stack.pop_back(); } else stack.push_back(name); continue; }
        std::string full;
        for (auto& s : stack) full += s + "/";
        full += name;
        if (!onFile(full, off, cs, sz)) return true;
    }
    return true;
}

bool srfInflate(const std::string& d, uint64_t off, uint64_t cs, uint64_t sz, std::string& out)
{
    if (off + cs > d.size()) return false;
    if (cs == sz) { out.assign(d, (size_t)off, (size_t)sz); return true; }
    size_t outLen = 0;
    void* p = tinfl_decompress_mem_to_heap(d.data() + off, (size_t)cs, &outLen, TINFL_FLAG_PARSE_ZLIB_HEADER);
    if (!p) return false;
    out.assign((const char*)p, outLen);
    mz_free(p);
    return true;
}

bool endsWithXml(const std::string& s)
{
    if (s.size() < 4) return false;
    const char* tail = s.c_str() + s.size() - 4;
    return tail[0] == '.' &&
           (tail[1] == 'x' || tail[1] == 'X') &&
           (tail[2] == 'm' || tail[2] == 'M') &&
           (tail[3] == 'l' || tail[3] == 'L');
}

} // namespace

bool srfRead(const std::wstring& path, const char* entry, std::string& out)
{
    std::wstring& cachedPath = g_srfPath;
    std::string& cached = g_srfData;
    if (cachedPath != path) {
        std::ifstream f(path, std::ios::binary);
        if (!f) return false;
        cached.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        cachedPath = path;
    }
    bool found = false;
    srfWalk(cached, [&](const std::string& full, uint64_t off, uint64_t cs, uint64_t sz) {
        if (full != entry) return true;
        found = srfInflate(cached, off, cs, sz, out);
        return false;
    });
    return found;
}

bool srfReadOnce(const std::wstring& path, const char* entry, std::string& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    bool found = false;
    srfWalk(data, [&](const std::string& full, uint64_t off, uint64_t cs, uint64_t sz) {
        if (full != entry) return true;
        found = srfInflate(data, off, cs, sz, out);
        return false;
    });
    return found;
}

bool srfForEachXml(const std::wstring& path,
                   const std::function<void(const std::string&, const std::string&)>& fn)
{
    if (!fn) return false;
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::string xml;
    return srfWalk(data, [&](const std::string& full, uint64_t off, uint64_t cs, uint64_t sz) {
        if (endsWithXml(full) && srfInflate(data, off, cs, sz, xml))
            fn(full, xml);
        return true;
    });
}

std::wstring skinPath() { return g_cubaseDir + L"\\Skins\\skin.srf"; }

void setCubaseDir(const std::wstring& dir)
{
    g_cubaseDirOverride = dir;
    std::replace(g_cubaseDirOverride.begin(), g_cubaseDirOverride.end(), L'/', L'\\');
    while (!g_cubaseDirOverride.empty() && g_cubaseDirOverride.back() == L'\\')
        g_cubaseDirOverride.pop_back();
}

void load()
{
    memset(g_hasOverride, 0, sizeof g_hasOverride);
    g_skinColors.clear();
    g_glyphs.clear();
    g_fontXml.clear();
    g_fontScale = 1.0f;
    g_nativePage = true;
    g_devMode = false;

    if (!g_cubaseDirOverride.empty()) {
        g_cubaseDir = g_cubaseDirOverride;
    } else {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        g_cubaseDir = exe;
        g_cubaseDir = g_cubaseDir.substr(0, g_cubaseDir.find_last_of(L'\\'));
    }
    std::wstring srf = g_cubaseDir + L"\\Skins\\skin.srf";

    std::string xml;
    for (const char* f : { "skin.xml", "preferencecolors.xml", "common.xml" }) {
        if (!srfRead(srf, f, xml)) { CU_LOGW("style: %s not found in skin.srf", f); continue; }
        scanTags(xml, "color", [](const std::string& t) {
            CuColor c; std::string n = attr(t, "name");
            if (!n.empty() && parseColor(attr(t, "value"), c)) g_skinColors[n] = c;
        });
        if (!strcmp(f, "skin.xml")) {             // fonts: kept until the first font() (evaluateFonts)
            size_t p = xml.find("<scheme>"), e = xml.find("</scheme>", p);
            if (p != std::string::npos && e != std::string::npos) g_fontXml = xml.substr(p, e - p);
        }
    }
    if (srfRead(srf, "icons.xml", xml)) {
        scanTags(xml, "iconglyph", [](const std::string& t) {
            std::string n = attr(t, "name"), u = attr(t, "unicode");
            if (n.empty() || u.size() < 2 || (u[0] != 'U' && u[0] != 'u')) return;
            g_glyphs[n] = strtoul(u.c_str() + 1, nullptr, 16);   // "Ue135" -> U+E135
        });
    }
    for (auto& [role, name] : kSkinBound) {
        auto it = g_skinColors.find(name);
        if (it != g_skinColors.end()) g_fallback[role] = it->second;
    }

    // user overrides: %APPDATA%\Cubays\style.json  { "colors": { "panel": "#2A2D31" }, "fontScale": 1.0 }
    std::ifstream sf(dataDir() + L"\\style.json", std::ios::binary);
    if (sf) {
        std::ostringstream ss; ss << sf.rdbuf();
        json::Value v; std::string err;
        if (json::parse(ss.str(), v, err)) {
            for (int i = 0; i < CU_COL_COUNT; ++i) {
                CuColor c;
                if (parseColor(v["colors"][kRoleNames[i]].str(), c)) { g_override[i] = c; g_hasOverride[i] = true; }
            }
            g_nativePage = v["nativeSettingsPage"].boolean(true);
            g_devMode = v["developer"].boolean(false);
            if (const std::string ll = v["logLevel"].str(); !ll.empty())
                logApplyConfigLevel(ll.c_str());
            double scale = v["fontScale"].num(1.0);
            if (scale > 0.5 && scale < 3.0) g_fontScale = (float)scale;
        } else CU_LOGW("style.json: %s", err.c_str());
    }
    useFallback();                             // live scene roles come with the first pollScene()
    CU_LOGI("style: %zu skin colours, %zu icon glyphs", g_skinColors.size(), g_glyphs.size());
    std::string().swap(xml);
    std::string().swap(g_srfData);             // drop the cached 20 MB archive
    g_srfPath.clear();
}

CuColor color(CuColorRole r) { return (r >= 0 && r < CU_COL_COUNT) ? g_roles[r] : 0xFFFF00FF; }

bool pollScene()
{
    cb::SceneState s;
    int r = cb::sceneState(s);
    if (r == 1 && s.fg == s.bg) { s.fg = 0xFFFFFFFF; s.bg = 0xFF000000; }   // legacy mode without fg / bg
    if (r == 1) {
        if (g_sceneStatus == 1 && s.base == g_scene.base && s.fg == g_scene.fg && s.bg == g_scene.bg &&
            s.mode == g_scene.mode && s.contrast == g_scene.contrast)
            return false;
        g_scene = s;
        g_sceneStatus = 1;
        computeLive(s);
        CU_LOGI("style: live scene base %08X fg %08X bg %08X mode %d contrast %.2f", s.base, s.fg, s.bg, s.mode,
                s.contrast);
    } else if (g_sceneStatus == 1) {
        g_sceneStatus = r < 0 ? -1 : 0;
        useFallback();
        CU_LOGW("style: scene %s, measured palette", r < 0 ? "not readable" : "not set up");
    } else {
        if (r < 0 && g_sceneStatus == 0) { g_sceneStatus = -1; CU_LOGW("style: live scene not available, measured palette"); }
        return false;
    }
    for (auto fn : g_changeListeners) fn();
    return true;
}

void onRolesChanged(void (*fn)()) { if (fn) g_changeListeners.push_back(fn); }

CuColor skinColor(const char* name, CuColor fallback)
{
    auto it = g_skinColors.find(name ? name : "");
    return it == g_skinColors.end() ? fallback : it->second;
}

uint32_t iconGlyph(const char* name)
{
    auto it = g_glyphs.find(name ? name : "");
    return it == g_glyphs.end() ? 0 : it->second;
}

const Font& font(CuFontRole r)
{
    if (!g_fontsReady) evaluateFonts();
    return g_fonts[(r >= 0 && r < CU_FONT_COUNT) ? r : 0];
}
std::wstring iconFontPath() { return g_cubaseDir + L"\\Fonts\\Steinberg Icons.ttf"; }
std::wstring iconFontFamily() { return L"Steinberg Icons"; }
bool nativeSettingsPage() { return g_nativePage; }
bool developerMode()
{
    if (g_devMode) return true;
    wchar_t buf[8]{};
    DWORD n = GetEnvironmentVariableW(L"CUBAYS_DEV", buf, _countof(buf));
    return n == 1 && buf[0] == L'1';
}

} // namespace cucu::style
