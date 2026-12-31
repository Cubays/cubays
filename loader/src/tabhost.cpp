// The Cubays host tabs (Lower Zone, Right Zone, Left Zone's Inspector and Channel columns): per-zone sub-tab strip +
// 设置标签 popup.
// Look: every colour from style roles (controls as overlays on the surface behind them), Segoe UI
// roles, Steinberg Icons glyphs under Cubase's names.
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <vector>
#include "canvas.h"
#include "cubase.h"
#include "json.h"
#include "log.h"
#include "replacefile.h"
#include "runtime.h"
#include "style.h"
#include "tabhost.h"
#include "zone_logic.h"
#include "zonetab.h"
#include <cubays/tab_light.h>

namespace cucu::tabhost {

namespace {

// ------------------------------------------------------------------ helpers
bool zh()
{
    static int cached = -1;
    if (cached < 0) {
        int lang = cb::uiLanguage();
        if (lang >= 0) cached = (lang == 9) ? 1 : 0;
        else return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
    }
    return cached != 0;
}
const char* T(const char* en, const char* zhs) { return zh() ? zhs : en; }

CuColor col(CuColorRole r) { return style::color(r); }
CuColor alpha(CuColor c, int a) { return (c & 0x00FFFFFFu) | ((uint32_t)std::clamp(a, 0, 255) << 24); }
// Cubase paints controls, text and glyphs as the scene's foreground over the surface behind them
// (reference rule 3; text / glyph 80 %, hover 5 %, pressed 25 %). The foreground is white in the dark
// theme; light mode swaps it, which shows as text darker than the zone.
CuColor ink(CuColor surface, float a)
{
    bool light = ((col(CU_COL_TEXT) >> 8) & 255u) < ((col(CU_COL_BACKGROUND) >> 8) & 255u);
    return cuOverlay(surface, light ? CU_BLACK : CU_WHITE, a);
}
bool inR(CuRect r, CuPoint p) { return p.x >= r.x && p.x < r.x + r.w && p.y >= r.y && p.y < r.y + r.h; }
uint32_t G(const char* n) { return style::iconGlyph(n); }

std::string jsonStr(const std::string& s)
{
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if ((unsigned char)c < 0x20) { char b[8]; sprintf_s(b, "\\u%04x", c); o += b; }
        else o += c;
    }
    return o + "\"";
}

// ------------------------------------------------------------------ prefs & per-zone host state
struct Layout {
    std::vector<std::string> order;
    std::set<std::string> hidden, popped;
};
struct Preset { std::string name; Layout l; };

struct Prefs {
    Layout l;
    std::string selected;
    int scrollbar = 0;                 // 0 when overflowing, 1 on hover, 2 never
    std::vector<Preset> presets;
};

struct HostView;

struct ZoneHost {
    uint32_t zone = CU_ZONE_LOWER;
    const char* hostId = "";           // its tab in Cubase's bar
    int32_t priority = 0;
    Prefs p;
    std::set<HostView*> views;
    Canvas* setup = nullptr;           // the open 设置标签 popup for this zone, if any
    CuCanvasClass hostCls{};
    bool registered = false;           // native host tab currently registered with Cubase
    bool syncing = false;              // inside syncHost (registering runs Cubase code that may call back)
};

// Priorities: Lower after Modulators (1050); Right after FlowRack (1000), before ProjectPluginPrimer (2000+);
// Left Zone and Channel column: after every built-in tab.
ZoneHost g_lower{ CU_ZONE_LOWER, "CubaysHostID", 1060 };
ZoneHost g_right{ CU_ZONE_RIGHT, "CubaysRightHostID", 1500 };
ZoneHost g_left{ CU_ZONE_LEFT, "CubaysLeftHostID", 1500 };
ZoneHost g_channel{ CU_ZONE_CHANNEL, "CubaysChannelHostID", 1500 };
ZoneHost* const g_hosts[] = { &g_lower, &g_right, &g_left, &g_channel };

ZoneHost& hostFor(uint32_t zone)
{
    for (ZoneHost* h : g_hosts) if (h->zone == zone) return *h;
    return g_lower;
}

// every zone but the Lower Zone hangs from the top of its column: popups open downwards there
bool topAnchored(const ZoneHost& zh) { return zh.zone != CU_ZONE_LOWER; }

std::wstring prefsPath() { return dataDir() + L"\\tabs.json"; }

void readLayout(const json::Value& v, Layout& l)
{
    l = {};
    for (auto& x : v["order"].a) l.order.push_back(x.str());
    for (auto& x : v["hidden"].a) l.hidden.insert(x.str());
    for (auto& x : v["popped"].a) l.popped.insert(x.str());
}

void readPrefsObj(const json::Value& v, Prefs& p)
{
    p = {};
    readLayout(v, p.l);
    p.selected = v["selected"].str();
    std::string sb = v["scrollbar"].str("auto");
    p.scrollbar = sb == "hover" ? 1 : sb == "never" ? 2 : 0;
    for (auto& pr : v["presets"].a) {
        Preset item;
        item.name = pr["name"].str();
        readLayout(pr, item.l);
        p.presets.push_back(std::move(item));
    }
}

std::string writeLayout(const Layout& l, const char* ind)
{
    auto arr = [](auto& c) { std::string s = "["; bool f = true;
        for (auto& x : c) { s += (f ? "" : ", ") + jsonStr(x); f = false; } return s + "]"; };
    std::ostringstream o;
    o << ind << "\"order\": " << arr(l.order) << ",\n" << ind << "\"hidden\": " << arr(l.hidden) << ",\n"
      << ind << "\"popped\": " << arr(l.popped);
    return o.str();
}

std::string writePrefsBody(const Prefs& p, const std::string& ind)
{
    std::ostringstream o;
    o << writeLayout(p.l, ind.c_str()) << ",\n"
      << ind << "\"selected\": " << jsonStr(p.selected) << ",\n"
      << ind << "\"scrollbar\": \"" << (p.scrollbar == 1 ? "hover" : p.scrollbar == 2 ? "never" : "auto") << "\",\n"
      << ind << "\"presets\": [";
    for (size_t i = 0; i < p.presets.size(); ++i)
        o << (i ? "," : "") << "\n" << ind << "  {\n"
          << ind << "    \"name\": " << jsonStr(p.presets[i].name) << ",\n"
          << writeLayout(p.presets[i].l, (ind + "    ").c_str()) << "\n"
          << ind << "  }";
    o << (p.presets.empty() ? "]" : "\n" + ind + "]");
    return o.str();
}

void loadPrefs()
{
    std::ifstream f(prefsPath(), std::ios::binary);
    if (!f) return;
    std::stringstream ss; ss << f.rdbuf();
    json::Value v; std::string err;
    if (!json::parse(ss.str(), v, err)) { CU_LOGW("tabs.json: %s (defaults used)", err.c_str()); return; }
    readPrefsObj(v, g_lower.p);
    for (ZoneHost* h : g_hosts) {
        if (h == &g_lower) continue;
        const auto& o = v[zone::prefsKey(h->zone)];
        if (o.kind == json::Value::Obj) readPrefsObj(o, h->p);
    }
}

void savePrefs()
{
    std::ostringstream o;
    o << "{\n" << writePrefsBody(g_lower.p, "  ");
    for (ZoneHost* h : g_hosts)
        if (h != &g_lower) o << ",\n  \"" << zone::prefsKey(h->zone) << "\": {\n" << writePrefsBody(h->p, "    ") << "\n  }";
    o << "\n}\n";
    // write next to it, then swap in: a crash mid-write never leaves a half file
    const std::wstring path = prefsPath(), tmp = path + L".tmp";
    bool ok;
    { std::ofstream f(tmp, std::ios::binary | std::ios::trunc); f << o.str(); f.flush(); ok = f.good(); }
    if (!ok) { DeleteFileW(tmp.c_str()); CU_LOGW("tabs.json: write failed, previous file kept"); return; }
    if (!replaceFile(tmp, path))
        CU_LOGW("tabs.json: replace failed (%lu)", GetLastError());
}

// ------------------------------------------------------------------ tab list
struct Item { std::string id, title; bool native, bound; int32_t light = 0; };

// Every canvas tab in `zh.zone` in the user's order; tabs seen for the first time
// join the order after the known ones, by priority.
std::vector<Item> allItems(ZoneHost& zh)
{
    auto ts = zone::tabs(zh.zone);
    std::vector<zone::TabInfo> fresh;
    for (auto& t : ts)
        if (t.canvas && std::find(zh.p.l.order.begin(), zh.p.l.order.end(), t.id) == zh.p.l.order.end()) fresh.push_back(t);
    std::sort(fresh.begin(), fresh.end(), [](auto& a, auto& b) { return a.priority != b.priority ? a.priority < b.priority : a.id < b.id; });
    for (auto& t : fresh) zh.p.l.order.push_back(t.id);
    std::vector<Item> v;
    for (auto& id : zh.p.l.order)
        for (auto& t : ts)
            if (t.id == id && t.canvas) v.push_back({ t.id, t.title, t.native, t.bound, t.light });
    return v;
}

std::vector<Item> stripItems(ZoneHost& zh)
{
    std::vector<Item> v;
    for (auto& i : allItems(zh)) if (!i.native && !zh.p.l.hidden.count(i.id)) v.push_back(i);
    return v;
}

// ------------------------------------------------------------------ menu popup
struct MenuItem {
    std::string text, right;
    bool check = false, disabled = false, header = false, sep = false, accentRight = false;
    std::function<void()> act;
};

struct Menu {
    std::vector<MenuItem> items;
    int hot = -1;
    float w = 200;
    bool armed = false;      // a press inside the menu: the release of the click that opened it never picks an item
};

constexpr float kMenuRow = 25, kMenuHead = 20, kMenuSep = 9, kMenuPad = 4;

float menuRowH(const MenuItem& m) { return m.sep ? kMenuSep : m.header ? kMenuHead : kMenuRow; }

int menuHit(Menu& m, float y)
{
    float top = kMenuPad;
    for (int i = 0; i < (int)m.items.size(); ++i) {
        float h = menuRowH(m.items[i]);
        if (y >= top && y < top + h) return (m.items[i].sep || m.items[i].header || m.items[i].disabled) ? -1 : i;
        top += h;
    }
    return -1;
}

void menuPaint(void* user, CuCanvas c)
{
    auto* m = static_cast<Menu*>(user);
    auto* k = reinterpret_cast<Canvas*>(c);
    CuRect b = k->bounds();
    // Cubase's command menu (PopupFrame): field fill, divider frame (reference 2.11 a)
    k->fillRect(b, col(CU_COL_FIELD), 3);
    k->strokeRect(b, col(CU_COL_DIVIDER), 3, 1);
    float y = kMenuPad;
    for (int i = 0; i < (int)m->items.size(); ++i) {
        auto& it = m->items[i];
        float h = menuRowH(it);
        if (it.sep) k->line({ 6, y + h / 2 }, { b.w - 6, y + h / 2 }, col(CU_COL_DIVIDER), 1);
        else if (it.header) {
            k->text({ 12, y, b.w - 24, h }, it.text.c_str(), CU_FONT_SMALL, col(CU_COL_TEXT_DISABLED), CU_ALIGN_LEFT);
            if (!it.right.empty())
                k->text({ 12, y, b.w - 24, h }, it.right.c_str(), CU_FONT_SMALL, col(CU_COL_TEXT_DISABLED), CU_ALIGN_RIGHT);
        } else {
            bool hot = i == m->hot;
            if (hot) k->fillRect({ 2, y, b.w - 4, h }, col(CU_COL_SELECTION), 2);
            CuColor tc = it.disabled ? col(CU_COL_TEXT_DIM) : hot ? ink(col(CU_COL_SELECTION), .8f) : col(CU_COL_TEXT);
            if (it.check) k->icon({ 6, y, 16, h }, G("checkmarkIcon"), tc, 12);   // white like Cubase's, not accent
            k->text({ 26, y, b.w - 36, h }, it.text.c_str(), CU_FONT_LABEL, tc, CU_ALIGN_LEFT);
            if (!it.right.empty())
                k->text({ 26, y, b.w - 38, h }, it.right.c_str(), CU_FONT_SMALL,
                        it.accentRight ? col(CU_COL_WARNING) : hot ? ink(col(CU_COL_SELECTION), .4f)   // dim on the light row
                                                                   : col(CU_COL_TEXT_DISABLED), CU_ALIGN_RIGHT);
        }
        y += h;
    }
}

void menuMouse(void* user, CuCanvas c, const CuMouseEvent* e)
{
    auto* m = static_cast<Menu*>(user);
    auto* k = reinterpret_cast<Canvas*>(c);
    int h = menuHit(*m, e->pos.y);
    if (e->kind == CU_MOUSE_MOVE || e->kind == CU_MOUSE_LEAVE) {
        int nh = e->kind == CU_MOUSE_LEAVE ? -1 : h;
        if (nh != m->hot) { m->hot = nh; k->invalidate(); }
        k->setCursor(0);
    } else if ((e->kind == CU_MOUSE_DOWN || e->kind == CU_MOUSE_DOUBLE) && e->buttons == CU_BUTTON_LEFT) {
        m->armed = true;
    } else if (e->kind == CU_MOUSE_UP && e->buttons == CU_BUTTON_LEFT && h >= 0 && m->armed) {
        auto act = m->items[h].act;
        k->closePopup();                          // runs the close handler (frees m)
        if (act) postToUi(act);                   // after the popup is gone
    }
}

void menuDestroyed(void* user, CuCanvas) { delete static_cast<Menu*>(user); }

// Opens a menu below `at` (screen pixels). When it does not fit below, it opens
// above `flipAbove` (the anchor's top edge), never over the button that opened it.
void openMenu(HWND owner, POINT at, std::vector<MenuItem> items, bool rightAligned = false, LONG flipAbove = LONG_MIN, uint32_t zone = 0)
{
    auto* m = new Menu{ std::move(items) };
    auto b = std::make_shared<CanvasBinding>();
    b->owner = "cubays";
    b->zone = zone;
    b->cls.user = m;
    b->cls.paint = menuPaint;
    b->cls.mouse = menuMouse;
    b->cls.destroyed = menuDestroyed;
    auto* k = new Canvas(b);
    float w = 160, h = kMenuPad * 2;
    for (auto& it : m->items) {
        h += menuRowH(it);
        if (!it.sep) w = std::max(w, 26 + k->measure(it.text.c_str(), CU_FONT_LABEL) + 24 +
                                     (it.right.empty() ? 0 : k->measure(it.right.c_str(), CU_FONT_SMALL) + 12));
    }
    m->w = w;
    POINT mon{ rightAligned ? at.x - 1 : at.x, at.y };   // a right edge is exclusive: stay on this monitor
    float s = Canvas::monitorScaleForPoint(mon);
    int pw = (int)std::lround(w * s), ph = (int)std::lround(h * s);
    MONITORINFO mi{ sizeof mi };
    GetMonitorInfoW(MonitorFromPoint(mon, MONITOR_DEFAULTTONEAREST), &mi);
    RECT wa = mi.rcWork;
    int x = rightAligned ? at.x - pw : at.x, y = at.y;
    if (y + ph > wa.bottom) y = std::max<int>(wa.top, (flipAbove != LONG_MIN ? flipAbove : at.y) - ph);
    x = std::clamp<int>(x, wa.left, std::max<int>(wa.left, wa.right - pw));
    if (!k->attachPopup(owner, { x, y, x + pw, y + ph }, [k] { k->release(); })) k->release();
}

// ------------------------------------------------------------------ host view
// The strip is a Cubase zone toolbar row (reference 2.1, 2.2, 2.10): 25 high from (0, 0), then a 6 px
// divider band with its line at y 29; mod canvases start below the band. Groups 5 apart: the tabs as one
// button group, the step arrows as a two-cell group, the overflow menu button at the far right.
constexpr float kStripH = 25, kBand = 6, kSbH = 12, kOvH = 4, kStepW = 25, kMoreW = 25, kGap = 5, kTabPad = 12, kTabPadNarrow = 8, kRad = 3;

struct TabBox { std::string id, title; float x = 0, w = 0; bool bound = true; int32_t light = 0; };

struct HostView {
    ZoneHost* host = nullptr;
    Canvas* self = nullptr;
    std::map<std::string, Canvas*> kids;       // strip canvases, one per mod tab, kept while hidden
    std::string sel;
    std::vector<TabBox> tabs;
    float scroll = 0, target = 0, total = 0;   // strip scroll (DIP)
    bool overflow = false, hover = false;
    CuRect viewR{}, prevR{}, nextR{}, moreR{}, sbR{}, thumbR{}, contentR{};
    int hotTab = -1; int hotBtn = 0;            // 1 prev, 2 next, 3 more
    // tab drag
    // (press is an index into tabs; pressId survives a relayout, which re-finds or cancels it)
    int press = -1; std::string pressId; float pressX = 0, pressScroll = 0, mouseX = 0; bool dragging = false; int dropAt = -1;
    // thumb drag
    bool thumbDrag = false; float thumbX0 = 0, thumbScroll0 = 0;
    bool creating = false;                      // inside kid(): a mod callback may re-enter changed()
};

void cancelPress(HostView& v)
{
    bool had = v.press >= 0;
    v.press = -1; v.pressId.clear(); v.dragging = false; v.dropAt = -1;
    if (had) v.self->captureMouse(false);
}

void layout(HostView& v);
void openSetup(HostView& v, POINT screen, bool rightAligned = false);
void refreshSetup(ZoneHost& zh);

float maxScroll(const HostView& v) { return std::max(0.f, v.total - v.viewR.w); }

bool showScrollbar(const HostView& v)
{
    int sb = v.host->p.scrollbar;
    return v.overflow && (sb == 0 || (sb == 1 && v.hover));
}

// the thumb's track inset at each end: the project bar keeps 14 for its arrows, the overlay bar has none
float sbInset(const HostView& v) { return v.host->p.scrollbar == 1 ? 0.f : 14.f; }

Canvas* kid(HostView& v, const std::string& id, bool create)
{
    auto it = v.kids.find(id);
    if (it != v.kids.end()) return it->second;
    if (!create || !v.self->hwnd() || v.creating) return nullptr;
    ZoneHost* zh = v.host;
    auto b = zone::bindingOf(id, zh->zone);
    if (!b) return nullptr;
    v.creating = true;                              // created / resized run mod code
    auto* c = new Canvas(b);                        // our reference
    bool ok = c->attachChild(v.self->hwnd(), v.contentR);
    if (!zh->views.count(&v)) { c->removed(); c->release(); return nullptr; }   // host went away meanwhile
    v.creating = false;
    // the tab may have been unregistered, moved to another zone, or popped out from inside those callbacks
    bool still = false;
    for (auto& t : zone::tabs(zh->zone))
        if (t.id == id) still = t.canvas && !t.native && zone::bindingOf(id, zh->zone) == b;
    if (!ok || !still) { c->removed(); c->release(); return nullptr; }
    v.kids[id] = c;
    return c;
}

void dropKid(HostView& v, const std::string& id)
{
    auto it = v.kids.find(id);
    if (it == v.kids.end()) return;
    Canvas* c = it->second;
    v.kids.erase(it);
    c->removed();
    c->release();
}

void showSelected(HostView& v)
{
    ZoneHost* zh = v.host;
    std::vector<Canvas*> toHide;
    for (auto& [id, c] : v.kids) {
        if (id != v.sel && c && !c->isDying()) {
            c->addRef();
            toHide.push_back(c);
        }
    }
    for (Canvas* c : toHide) {
        c->setVisible(false);
        c->release();
    }
    if (!zh->views.count(&v) || v.sel.empty()) return;
    if (Canvas* c = kid(v, v.sel, true)) {
        c->addRef();
        c->place(v.contentR);
        if (zh->views.count(&v)) {
            auto it = v.kids.find(v.sel);
            if (it != v.kids.end() && it->second == c) c->setVisible(true);
        }
        c->release();
    }
}

void reveal(HostView& v, const std::string& id)
{
    bool narrow = (v.host->zone != CU_ZONE_LOWER || v.self->bounds().w < 400.f);
    float pad = narrow ? std::min(12.f, v.viewR.w * 0.15f) : 24.f;
    for (auto& t : v.tabs) {
        if (t.id != id) continue;
        if (t.x - pad < v.target) v.target = t.x - pad;
        else if (t.x + t.w + pad > v.target + v.viewR.w) v.target = t.x + t.w + pad - v.viewR.w;
        v.target = std::clamp(v.target, 0.f, maxScroll(v));
    }
}

void select(HostView& v, const std::string& id)
{
    ZoneHost* zh = v.host;
    if (v.sel != id) {
        v.sel = id;
        zh->p.selected = id;
        savePrefs();
    }
    showSelected(v);
    if (!zh->views.count(&v)) return;
    reveal(v, id);
    v.self->invalidate();
}

void layout(HostView& v)
{
    ZoneHost& zh = *v.host;
    Canvas* k = v.self;
    CuRect b = k->bounds();
    auto items = stripItems(zh);
    bool narrow = (zh.zone != CU_ZONE_LOWER || b.w < 400.f);
    float tabPad = narrow ? kTabPadNarrow : kTabPad;
    float singleCap = std::max(44.f, b.w - kMoreW - kGap - 1.f);
    float multiCap = std::max(64.f, (b.w - kMoreW - kGap - kStepW * 2 - kGap) * 0.85f);

    v.tabs.clear();
    float x = 0;
    for (auto& i : items) {
        float w = tabPad + k->measure(i.title.c_str(), CU_FONT_LABEL) + tabPad;
        if (narrow) {
            float cap = items.size() == 1 ? singleCap : multiCap;
            if (w > cap) w = cap;
        }
        w = std::ceil(std::max(36.f, w));
        v.tabs.push_back({ i.id, i.title, x, w, i.bound, i.light });
        x += w;
    }
    v.total = v.tabs.empty() ? 0 : x + 1;                   // + the group's right outline
    float right = b.w - kMoreW - kGap;
    v.overflow = v.total > right + 0.5f;
    if (v.overflow) {
        right -= kStepW * 2 + kGap;
        v.prevR = { right + kGap, 0, kStepW, kStripH };
        v.nextR = { right + kGap + kStepW, 0, kStepW, kStripH };
    } else { v.prevR = v.nextR = {}; }
    v.viewR = { 0, 0, std::max(0.f, right), kStripH };
    v.moreR = { b.w - kMoreW, 0, kMoreW, kStripH };
    bool sb = showScrollbar(v);
    bool reserve = v.overflow && zh.p.scrollbar == 0;         // hover mode overlays, never shifts content
    // auto: the project bar (reference 2.12 a) reserved below the strip, y 25-37; hover: a 4 px overlay
    // bar (2.12 b) in the band above its line, y 25-29, so it covers no caption, outline or button
    v.sbR = !sb ? CuRect{} : reserve ? CuRect{ 0, kStripH, b.w, kSbH } : CuRect{ 0, kStripH, b.w, kOvH };
    float top = kStripH + (reserve ? kSbH : 0) + kBand;      // 31 without a reserved scrollbar
    v.contentR = { 0, top, b.w, std::max(0.f, b.h - top) };
    v.target = std::clamp(v.target, 0.f, maxScroll(v));
    v.scroll = std::clamp(v.scroll, 0.f, maxScroll(v));
    if (sb) {
        float in = sbInset(v);
        CuRect tr = reserve ? CuRect{ in, v.sbR.y + 2, std::max(1.f, b.w - 2 * in), kSbH - 4 }
                            : CuRect{ in, v.sbR.y, std::max(1.f, b.w - 2 * in), kOvH };
        float tw = std::min(tr.w, std::max(24.f, tr.w * v.viewR.w / std::max(1.f, v.total)));
        float tx = tr.x + (maxScroll(v) > 0 ? (tr.w - tw) * v.scroll / maxScroll(v) : 0);
        v.thumbR = { tx, tr.y, tw, tr.h };
    } else v.thumbR = {};

    // keep a valid selection
    bool ok = false;
    for (auto& t : v.tabs) ok = ok || t.id == v.sel;
    if (!ok) {
        v.sel.clear();
        for (auto& t : v.tabs) if (t.id == zh.p.selected) v.sel = t.id;
        if (v.sel.empty() && !v.tabs.empty()) v.sel = v.tabs[0].id;
    }
    // a tab press / drag survives a relayout only while its tab is still in the strip
    if (v.press >= 0) {
        int f = -1;
        for (int i = 0; i < (int)v.tabs.size(); ++i) if (v.tabs[i].id == v.pressId) f = i;
        if (f < 0) cancelPress(v);
        else { v.press = f; v.dropAt = std::clamp(v.dropAt, 0, (int)v.tabs.size() - 1); }
    }
    std::vector<Canvas*> toPlace;
    toPlace.reserve(v.kids.size());
    for (auto& [id, c] : v.kids) {
        if (c && !c->isDying()) { c->addRef(); toPlace.push_back(c); }
    }
    CuRect contentR = v.contentR;
    for (Canvas* c : toPlace) {
        c->place(contentR);
        c->release();
    }
}

int tabAt(HostView& v, float x)
{
    if (x < v.viewR.x || x >= v.viewR.x + v.viewR.w) return -1;
    float sx = x - v.viewR.x + v.scroll;
    for (int i = 0; i < (int)v.tabs.size(); ++i)
        if (sx >= v.tabs[i].x && sx < v.tabs[i].x + v.tabs[i].w) return i;
    return -1;
}

int hiddenCount(HostView& v)
{
    int n = 0;
    for (auto& t : v.tabs) if (t.x < v.scroll - 1 || t.x + t.w > v.scroll + v.viewR.w + 1) ++n;
    return n;
}

// where a dragged tab would land, from its current left edge (strip coordinates)
int dropIndex(HostView& v, float left)
{
    int from = v.press;
    float w = v.tabs[from].w, mid = left + w / 2;
    int t = from;
    for (int i = 0; i < (int)v.tabs.size(); ++i) {
        if (i == from) continue;
        float c = v.tabs[i].x + v.tabs[i].w / 2;
        if (i < from && mid < c) t = std::min(t, i);
        if (i > from && mid > c) t = std::max(t, i);
    }
    return t;
}

float dragLeft(HostView& v)
{
    const auto& d = v.tabs[v.press];
    float dx = (v.mouseX - v.pressX) + (v.scroll - v.pressScroll);
    return std::clamp(d.x + dx, 0.f, std::max(0.f, v.total - d.w));
}

void commitDrag(HostView& v)
{
    ZoneHost& zh = *v.host;
    int from = v.press, to = v.dropAt;
    if (from < 0 || to < 0 || from == to) return;
    std::string id = v.tabs[from].id;
    std::vector<std::string> ids;
    for (auto& t : v.tabs) if (t.id != id) ids.push_back(t.id);
    auto& order = zh.p.l.order;
    order.erase(std::remove(order.begin(), order.end(), id), order.end());
    size_t at;
    if (to < (int)ids.size()) at = std::find(order.begin(), order.end(), ids[to]) - order.begin();
    else at = (std::find(order.begin(), order.end(), ids.back()) - order.begin()) + 1;
    order.insert(order.begin() + std::min(at, order.size()), id);
    savePrefs();
    CU_LOGI("tabs: %s moved %s %s", id.c_str(), to < (int)ids.size() ? "before" : "after",
            to < (int)ids.size() ? ids[to].c_str() : ids.back().c_str());
    changed(zh.zone);
}

// One cell of a Cubase button group (reference 2.1): cells abut and share one 1 px divider; only the
// group's outer corners round. r starts at the cell's left edge column and, for the last cell, ends with
// the group's right outline. A cell also draws its right edge (the next cell's left column), so the cell
// drawn last (the selected tab) owns both of its edges.
void groupCell(Canvas* k, CuRect r, bool first, bool last, CuColor fill, CuColor edge)
{
    constexpr float e = 8;                                   // past the clip: inner corners stay square
    float right = r.x + r.w + (last ? 0 : 1);
    float sx = first ? r.x : r.x - e, sr = last ? right : right + e;
    k->pushClip({ r.x, r.y, right - r.x, r.h });
    k->fillRect({ sx, r.y, sr - sx, r.h }, fill, kRad);
    k->strokeRect({ sx, r.y, sr - sx, r.h }, edge, kRad, 1);
    if (!first) k->line({ r.x + 0.5f, r.y }, { r.x + 0.5f, r.y + r.h }, edge, 1);
    if (!last) k->line({ right - 0.5f, r.y }, { right - 0.5f, r.y + r.h }, edge, 1);
    k->popClip();
}

// a tab: a 25-high text button in the tabs group; selected (and dragged) = grey selection, not accent
void drawTab(Canvas* k, const TabBox& t, float x, bool first, bool last, bool sel, bool hot, bool pressed, bool lifted)
{
    bool on = sel || lifted;
    CuColor fill = on ? col(CU_COL_SELECTION)
                 : pressed ? ink(col(CU_COL_BACKGROUND), .25f)            // pressed = surface + 25 %
                 : hot ? ink(col(CU_COL_BUTTON_ZONE), .05f) : col(CU_COL_BUTTON_ZONE);
    groupCell(k, { x, 0, t.w + (last ? 1 : 0), kStripH }, first, last, fill,
              on ? col(CU_COL_SELECTION_BORDER) : col(CU_COL_DIVIDER));
    CuColor tc = !t.bound ? col(CU_COL_WARNING) : ink(fill, .8f);
    const bool lit = t.bound && t.light != CU_LIGHT_NONE;
    if (lit) {
        const CuColor lamp = cuTabLightColor(t.light, GetTickCount64(), col(CU_COL_BACKGROUND), col(CU_COL_ACCENT),
                                             col(CU_COL_BYPASS), col(CU_COL_WARNING));
        k->fillRect({ x + 3, 9, 7, 7 }, lamp, 3.5f);
    }
    const float pad = lit ? 12.f : 4.f;
    k->text({ x + pad, 0, std::max(0.f, t.w - pad - 4), kStripH }, t.title.c_str(), CU_FONT_LABEL, tc, CU_ALIGN_CENTER);
}

void hostPaint(void*, CuCanvas c)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    auto* v = static_cast<HostView*>(k->data());
    if (!v || !v->host) return;
    ZoneHost& zh = *v->host;
    CuRect b = k->bounds();
    k->fillRect({ 0, 0, b.w, v->contentR.y }, col(CU_COL_BACKGROUND), 0);

    // tabs: other cells first, then the selected one so its outline wins over the shared dividers
    k->pushClip(v->viewR);
    float ox = v->viewR.x - v->scroll;
    int from = v->dragging ? v->press : -1;
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < (int)v->tabs.size(); ++i) {
            auto& t = v->tabs[i];
            bool sel = t.id == v->sel;
            if (i == from || sel != (pass == 1)) continue;
            float shift = 0;
            if (from >= 0) {
                float w = v->tabs[from].w;
                if (from < v->dropAt && i > from && i <= v->dropAt) shift = -w;
                if (from > v->dropAt && i >= v->dropAt && i < from) shift = w;
            }
            float sx = t.x + shift;
            drawTab(k, t, ox + sx, sx < 0.5f, sx + t.w > v->total - 1.5f, sel,
                    i == v->hotTab && !v->dragging, i == v->press && !v->dragging, false);
        }
    if (from >= 0) drawTab(k, v->tabs[from], ox + dragLeft(*v), true, true, v->tabs[from].id == v->sel, false, false, true);
    k->popClip();

    CuColor btn = col(CU_COL_BUTTON_ZONE), hotBtn = ink(btn, .05f);
    if (v->overflow) {                                       // [◀|▶] group
        auto step = [&](CuRect r, const char* g, bool first, bool en, bool hot) {
            CuColor f = hot && en ? hotBtn : btn;
            groupCell(k, r, first, !first, f, col(CU_COL_DIVIDER));
            k->icon(r, G(g), en ? ink(f, .8f) : col(CU_COL_TEXT_DIM), 12);
        };
        step(v->prevR, "leftArrowFlatIcon", true, v->scroll > 1, v->hotBtn == 1);
        step(v->nextR, "rightArrowFlatIcon", false, v->scroll < maxScroll(*v) - 1, v->hotBtn == 2);
    }

    // overflow menu: a raised toolbar button (how many tabs are out of view is in the menu)
    CuColor mf = v->hotBtn == 3 ? hotBtn : btn;
    groupCell(k, v->moreR, true, true, mf, col(CU_COL_DIVIDER));
    k->icon(v->moreR, G("listIcon"), ink(mf, .8f), 14);

    // hover mode: overlay scrollbar (reference 2.12 b: 4 px, dark track, light thumb), shown while hovered
    if (v->sbR.w > 0 && zh.p.scrollbar == 1) {
        k->fillRect(v->sbR, col(CU_COL_SCROLLBAR_TRACK), 0);
        k->fillRect(v->thumbR, col(CU_COL_SCROLLBAR), 0);
    }
    // otherwise project-window style (reference 2.12 a: raised track, light pill thumb, arrows)
    else if (v->sbR.w > 0) {
        k->fillRect(v->sbR, btn, 0);
        CuColor arrow = ink(btn, .3f);                       // ~125, the project scrollbar's 115-130 arrows
        k->icon({ 2, v->sbR.y, 10, kSbH }, G("leftArrowFlatIcon"), arrow, 10);
        k->icon({ b.w - 12, v->sbR.y, 10, kSbH }, G("rightArrowFlatIcon"), arrow, 10);
        k->fillRect(v->thumbR, col(CU_COL_SCROLLBAR_THUMB_HI), v->thumbR.h / 2);
    }

    float line = v->contentR.y - 2;                          // y 29: the band's line, full width
    k->line({ 0, line + 0.5f }, { b.w, line + 0.5f }, col(CU_COL_DIVIDER), 1);

    if (v->tabs.empty()) {
        bool any = !allItems(zh).empty();
        const char* msg = any ? T("Every mod tab is hidden or popped out", "所有 mod 标签都已隐藏或独立")
                              : T("No mod has a tab yet", "还没有 mod 提供标签");
        k->text({ 16, v->contentR.y, b.w - 32, v->contentR.h }, msg, CU_FONT_LABEL, col(CU_COL_TEXT_DIM), CU_ALIGN_CENTER);
    }
}

void step(HostView& v, int dir)
{
    float vs = v.target, vw = v.viewR.w;
    bool narrow = (v.host->zone != CU_ZONE_LOWER || v.self->bounds().w < 400.f);
    float pad = narrow ? 8.f : 24.f;
    if (dir > 0) {
        for (auto& t : v.tabs) if (t.x + t.w > vs + vw + 1) { v.target = t.x + t.w - vw + pad; break; }
    } else {
        for (auto it = v.tabs.rbegin(); it != v.tabs.rend(); ++it) if (it->x < vs - 1) { v.target = it->x - pad; break; }
    }
    v.target = std::clamp(v.target, 0.f, maxScroll(v));
}

POINT toScreen(Canvas* k, float x, float y)
{
    POINT p{ (LONG)std::lround(x * k->scale()), (LONG)std::lround(y * k->scale()) };
    ClientToScreen(k->hwnd(), &p);
    return p;
}

void openOverflow(HostView& v)
{
    ZoneHost* zh = v.host;
    std::vector<MenuItem> m;
    int hid = hiddenCount(v);                    // tabs scrolled out of the strip's view
    m.push_back({ T("In the Cubays tab", "Cubays 中的 mod"),
                  hid ? std::to_string(hid) + T(" out of view", " 个在可视范围外") : "", false, false, true });
    for (auto& t : v.tabs) {
        MenuItem it{ t.title, t.bound ? "" : T("not loaded", "未加载"), t.id == v.sel };
        it.accentRight = !t.bound;
        HostView* pv = &v; std::string id = t.id;
        it.act = [zh, pv, id] { if (zh->views.count(pv)) select(*pv, id); };
        m.push_back(it);
    }
    std::vector<MenuItem> hidden, popped;
    for (auto& i : allItems(*zh)) {
        std::string id = i.id;
        if (i.native) popped.push_back({ i.title, T("Cubase tab", "原生标签"), false, true });
        else if (zh->p.l.hidden.count(i.id)) {
            MenuItem it{ i.title, T("show", "显示") };
            HostView* pv = &v;
            it.act = [zh, pv, id] {
                zh->p.l.hidden.erase(id);
                savePrefs();
                changed(zh->zone);
                if (zh->views.count(pv)) select(*pv, id);
            };
            hidden.push_back(it);
        }
    }
    if (!hidden.empty()) {
        m.push_back({ "", "", false, false, false, true });
        m.push_back({ T("Hidden", "已隐藏"), "", false, false, true });
        m.insert(m.end(), hidden.begin(), hidden.end());
    }
    if (!popped.empty()) {
        m.push_back({ "", "", false, false, false, true });
        m.push_back({ T("Popped out", "已独立成标签"), "", false, false, true });
        m.insert(m.end(), popped.begin(), popped.end());
    }
    m.push_back({ "", "", false, false, false, true });
    MenuItem setup{ T("Set up Tabs...", "设置标签…"), T("right-click", "右键标签栏") };
    HostView* pv = &v;
    setup.act = [zh, pv] {
        if (!zh->views.count(pv)) return;
        float anchorY = topAnchored(*zh) ? kStripH : 0.f;
        openSetup(*pv, toScreen(pv->self, pv->moreR.x + pv->moreR.w, anchorY), true);
    };
    m.push_back(setup);
    openMenu(v.self->hwnd(), toScreen(v.self, v.moreR.x + v.moreR.w, kStripH), std::move(m), true,
             toScreen(v.self, 0, 0).y, zh->zone);
}

// Run fn on the shown strip canvas from a host callback. The canvas and its binding
// are pinned like Canvas::wndProc does: the mod may unregister its own tab inside.
// fn calls the mod's class, so it runs through callMod (runtime.h); a fault returns {}.
template <class F> auto withShownKid(HostView& v, const char* what, F fn) -> decltype(fn((Canvas*)nullptr, (CanvasBinding*)nullptr))
{
    Canvas* c = v.sel.empty() ? nullptr : kid(v, v.sel, false);
    auto b = c ? zone::bindingOf(v.sel, v.host->zone) : nullptr;
    if (!c || !b || b.get() != c->binding()) return {};
    c->addRef();
    decltype(fn(c, b.get())) r{};
    callMod(b->codeOwner(), what, [&] { r = fn(c, b.get()); });
    c->release();
    return r;
}

// forward a mouse event at host coordinates to the shown strip canvas
void forwardMouse(HostView& v, const CuMouseEvent* e)
{
    CuMouseEvent f = *e;
    f.pos.y -= v.contentR.y;
    withShownKid(v, "canvas mouse", [&](Canvas* c, CanvasBinding* b) {
        if (b->cls.mouse) b->cls.mouse(b->cls.user, (CuCanvas)c, &f);
        return 0;
    });
}

void hostMouse(void*, CuCanvas c, const CuMouseEvent* e)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    auto* v = static_cast<HostView*>(k->data());
    if (!v || !v->host) return;
    ZoneHost& zh = *v->host;
    CuPoint p = e->pos;
    bool inStrip = p.y < kStripH || (v->sbR.w > 0 && inR(v->sbR, p));

    switch (e->kind) {
    case CU_MOUSE_WHEEL:
        if (!inStrip) { forwardMouse(*v, e); return; }
        // vertical wheel scrolls the strip (up = towards the start), tilt / swipe right = right
        v->target = std::clamp(v->target - e->wheelY * 60.f + e->wheelX * 60.f, 0.f, maxScroll(*v));
        k->invalidate();
        return;
    case CU_MOUSE_DOWN:
    case CU_MOUSE_DOUBLE:
        if (e->buttons == CU_BUTTON_RIGHT && (inStrip || v->tabs.empty())) {
            if (v->press >= 0 || v->thumbDrag) return;   // mid-drag: ignore
            openSetup(*v, toScreen(k, p.x, p.y));
            return;
        }
        if (e->buttons != CU_BUTTON_LEFT || !inStrip) return;
        // both bars sit below the tabs (the hover one in the band), so the whole bar takes clicks
        if (v->sbR.w > 0 && inR(v->sbR, p)) {
            if (inR(v->thumbR, p)) { v->thumbDrag = true; v->thumbX0 = p.x; v->thumbScroll0 = v->scroll; k->captureMouse(true); }
            else if (p.x < sbInset(*v)) v->target -= 40;
            else if (p.x > v->sbR.w - sbInset(*v)) v->target += 40;
            else v->target += (p.x < v->thumbR.x ? -1 : 1) * v->viewR.w * 0.9f;
            v->target = std::clamp(v->target, 0.f, maxScroll(*v));
            k->invalidate();
            return;
        }
        if (v->overflow && inR(v->prevR, p)) { step(*v, -1); k->invalidate(); return; }
        if (v->overflow && inR(v->nextR, p)) { step(*v, 1); k->invalidate(); return; }
        if (inR(v->moreR, p)) { openOverflow(*v); return; }
        if (int i = tabAt(*v, p.x); i >= 0) {
            v->press = i; v->pressId = v->tabs[i].id;
            v->pressX = v->mouseX = p.x; v->pressScroll = v->scroll; v->dragging = false; v->dropAt = i;
            k->captureMouse(true);
        }
        return;
    case CU_MOUSE_MOVE: {
        v->mouseX = p.x;
        if (v->thumbDrag) {
            float trackW = std::max(1.f, k->bounds().w - 2 * sbInset(*v) - v->thumbR.w);
            v->scroll = v->target = std::clamp(v->thumbScroll0 + (p.x - v->thumbX0) * maxScroll(*v) / trackW, 0.f, maxScroll(*v));
            layout(*v); k->invalidate();
            return;
        }
        if (v->press >= 0) {
            if (!v->dragging && std::fabs(p.x - v->pressX) >= 4) v->dragging = true;
            if (v->dragging) { v->dropAt = dropIndex(*v, dragLeft(*v)); k->setCursor(4); k->invalidate(); }
            return;
        }
        bool hov = p.y < kStripH + kSbH;
        int ht = inStrip ? tabAt(*v, p.x) : -1;
        int hb = !inStrip ? 0 : (v->overflow && inR(v->prevR, p)) ? 1 : (v->overflow && inR(v->nextR, p)) ? 2 : inR(v->moreR, p) ? 3 : 0;
        if (ht != v->hotTab || hb != v->hotBtn || hov != v->hover) {
            bool relayout = hov != v->hover && zh.p.scrollbar == 1;
            v->hotTab = ht; v->hotBtn = hb; v->hover = hov;
            if (relayout) layout(*v);
            k->invalidate();
        }
        k->setCursor(0);
        return;
    }
    case CU_MOUSE_UP:
        if (e->buttons != CU_BUTTON_LEFT) return;    // presses and thumb drags are left-button only
        if (v->thumbDrag) { v->thumbDrag = false; k->captureMouse(false); k->invalidate(); return; }
        if (v->press >= 0) {
            // take the state first: nothing below may see a half-finished press
            std::string id = v->pressId;
            bool dragged = v->dragging;
            if (dragged) commitDrag(*v);            // uses press / dropAt
            v->press = -1; v->pressId.clear(); v->dragging = false; v->dropAt = -1;
            k->captureMouse(false);
            k->setCursor(0);
            if (!dragged && !id.empty()) select(*v, id);
            k->invalidate();
        }
        return;
    case CU_MOUSE_LEAVE:
        if (v->hotTab != -1 || v->hotBtn || v->hover) {
            bool relayout = v->hover && zh.p.scrollbar == 1;
            v->hotTab = -1; v->hotBtn = 0; v->hover = false;
            if (relayout) layout(*v);
            k->invalidate();
        }
        return;
    case CU_MOUSE_CAPTURE_LOST:                  // taken away (popup, Alt-Tab): drop the drag
        v->thumbDrag = false;
        v->press = -1; v->pressId.clear(); v->dragging = false; v->dropAt = -1;
        k->invalidate();
        return;
    default: return;
    }
}

int hostKey(void*, CuCanvas c, const CuKeyEvent* e)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    auto* v = static_cast<HostView*>(k->data());
    if (!v) return 0;
    if (v->press >= 0 && e->down && e->vkey == VK_ESCAPE) {        // cancel a tab drag
        cancelPress(*v);
        k->invalidate();
        return 1;
    }
    // Cubase forwards keys to the tab's view (ours): hand them to the shown mod
    return withShownKid(*v, "canvas key", [&](Canvas* kc, CanvasBinding* b) {
        return b->cls.key ? b->cls.key(b->cls.user, (CuCanvas)kc, e) : 0;
    });
}

void hostTimer(void*, CuCanvas c)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    auto* v = static_cast<HostView*>(k->data());
    if (!v) return;
    for (const TabBox& t : v->tabs)
        if (t.light == CU_LIGHT_WORKING && t.x + t.w > v->scroll && t.x < v->scroll + v->viewR.w) {
            k->invalidate();
            break;
        }
    if (v->dragging) {                                   // auto-scroll near the strip ends
        float sp = v->mouseX < v->viewR.x + 30 ? -8.f : v->mouseX > v->viewR.x + v->viewR.w - 30 ? 8.f : 0.f;
        if (sp) { v->target = std::clamp(v->scroll + sp, 0.f, maxScroll(*v)); v->scroll = v->target; v->dropAt = dropIndex(*v, dragLeft(*v)); layout(*v); k->invalidate(); }
        return;
    }
    if (std::fabs(v->target - v->scroll) > 0.5f) {
        v->scroll += (v->target - v->scroll) * 0.4f;
        if (std::fabs(v->target - v->scroll) <= 0.5f) v->scroll = v->target;
        layout(*v);
        k->invalidate();
    }
}

void hostResized(void*, CuCanvas c, float, float)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    if (auto* v = static_cast<HostView*>(k->data())) {
        ZoneHost* zh = v->host;
        layout(*v);
        if (!zh->views.count(v)) return;
        showSelected(*v);
        if (zh->views.count(v)) k->invalidate();
    }
}

void hostCreated(void* user, CuCanvas c)
{
    auto* zh = static_cast<ZoneHost*>(user);
    auto* k = reinterpret_cast<Canvas*>(c);
    auto* v = new HostView;
    v->host = zh;
    v->self = k;
    v->sel = zh->p.selected;
    k->setData(v);
    zh->views.insert(v);
}

void hostDetached(void*, CuCanvas c)
{
    // the window goes away: strip canvases are its children, drop them now
    auto* k = reinterpret_cast<Canvas*>(c);
    if (auto* v = static_cast<HostView*>(k->data())) {
        v->thumbDrag = false;
        v->press = -1; v->pressId.clear(); v->dragging = false; v->dropAt = -1;
        v->hotTab = -1; v->hotBtn = 0; v->hover = false;
        for (auto ids = v->kids; auto& [id, kc] : ids) dropKid(*v, id);
    }
}

void hostDestroyed(void*, CuCanvas c)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    auto* v = static_cast<HostView*>(k->data());
    if (!v) return;
    ZoneHost* zh = v->host;
    for (auto ids = v->kids; auto& [id, kc] : ids) dropKid(*v, id);
    if (zh) zh->views.erase(v);
    k->setData(nullptr);
    delete v;
}

CuCanvasClass makeHostClass(ZoneHost* zh)
{
    CuCanvasClass c{};
    c.user = zh;
    c.paint = hostPaint;
    c.resized = hostResized;
    c.mouse = hostMouse;
    c.key = hostKey;
    c.timer = hostTimer;
    c.created = hostCreated;
    c.destroyed = hostDestroyed;
    c.detached = hostDetached;
    return c;
}

// ------------------------------------------------------------------ 设置标签
struct Setup {
    ZoneHost* host = nullptr;
    HostView* view = nullptr;                // where it was opened from (may close first)
    std::vector<Item> items;
    float listScroll = 0;
    int hot = -1, hotPart = 0;               // part: 1 box/row, 2 pop button
    int hotBtn = 0;                          // 1 close, 2 preset, 3 show all, 4 reset
    int press = -1; std::string pressId; float pressY = 0, mouseY = 0; bool dragging = false; int dropAt = -1;
    bool thumbDrag = false; float thumbY0 = 0, thumbScroll0 = 0;   // list scrollbar thumb drag
    CuRect listR{}, closeR{}, presetR{}, allR{}, resetR{};
};

constexpr float kSuW = 300, kSuHead = kPaletteHead, kSuRow = 34, kSuPad = 10, kSuBtn = 32;
constexpr int kSuRows = 8;

// hidden / popped entries of mods that are not loaded right now do not count
// (and are kept: the mod may come back)
bool anyLoaded(ZoneHost& zh, const std::set<std::string>& s)
{
    for (auto& t : zone::tabs(zh.zone)) if (t.canvas && s.count(t.id)) return true;
    return false;
}

bool isDefaultLayout(ZoneHost& zh)
{
    return !anyLoaded(zh, zh.p.l.hidden) && !anyLoaded(zh, zh.p.l.popped) && [&] {
        auto ts = zone::tabs(zh.zone);
        std::vector<std::pair<int, std::string>> d;
        for (auto& t : ts) if (t.canvas) d.push_back({ t.priority, t.id });
        std::sort(d.begin(), d.end());
        std::vector<std::string> cur;
        for (auto& i : allItems(zh)) cur.push_back(i.id);
        std::vector<std::string> def;
        for (auto& x : d) def.push_back(x.second);
        return cur == def;
    }();
}

// apply a layout: order / hidden / popped, popping tabs in and out of Cubase's bar
void applyLayout(ZoneHost& zh, const Layout& l)
{
    zh.p.l.order = l.order;
    zh.p.l.hidden = l.hidden;
    auto items = allItems(zh);
    for (auto& i : items) {
        bool want = l.popped.count(i.id) > 0;
        if (want != i.native) zone::setNative(i.id, want);
    }
    // ids of mods not loaded now keep what the layout says; loaded ones record what happened
    zh.p.l.popped = l.popped;
    for (auto& i : allItems(zh)) { if (i.native) zh.p.l.popped.insert(i.id); else zh.p.l.popped.erase(i.id); }
    savePrefs();
    changed(zh.zone);
}

void setPopped(ZoneHost& zh, const std::string& id, bool on)
{
    if (zone::setNative(id, on)) {
        if (on) { zh.p.l.popped.insert(id); zh.p.l.hidden.erase(id); }
        else zh.p.l.popped.erase(id);
    }
    savePrefs();
    changed(zh.zone);
}

void setupLayout(Setup& s, Canvas* k)
{
    CuRect b = k->bounds();
    s.items = allItems(*s.host);
    if (s.press >= 0) {                      // follow the pressed row, or drop the press when it is gone
        auto it = std::find_if(s.items.begin(), s.items.end(), [&](const Item& i) { return i.id == s.pressId; });
        if (it == s.items.end()) { s.press = -1; s.pressId.clear(); s.dragging = false; }
        else { s.press = (int)(it - s.items.begin()); s.dropAt = std::clamp(s.dropAt, 0, (int)s.items.size()); }
    }
    s.closeR = { b.w - 32, 6, 26, 24 };
    float rows = (float)std::min<int>(kSuRows, std::max<int>(1, (int)s.items.size()));
    s.listR = { kSuPad, kSuHead + 6, b.w - kSuPad * 2, rows * kSuRow };
    float y = s.listR.y + s.listR.h + 10;
    s.presetR = { kSuPad, y, b.w - kSuPad * 2, 30 }; y += 30 + 8;
    s.allR = { kSuPad, y, b.w - kSuPad * 2, kSuBtn }; y += kSuBtn + 6;
    s.resetR = { kSuPad, y, b.w - kSuPad * 2, kSuBtn };
    float maxS = std::max(0.f, s.items.size() * kSuRow - s.listR.h);
    s.listScroll = std::clamp(s.listScroll, 0.f, maxS);
}

float setupHeight(size_t n)
{
    float rows = (float)std::min<int>(kSuRows, std::max<int>(1, (int)n));
    return kSuHead + 6 + rows * kSuRow + 10 + 30 + 8 + kSuBtn + 6 + kSuBtn + kSuPad;
}

int setupRowAt(Setup& s, CuPoint p)
{
    if (!inR(s.listR, p) || p.x > s.listR.x + s.listR.w - 8) return -1;   // the last 8 px: list scrollbar
    int i = (int)((p.y - s.listR.y + s.listScroll) / kSuRow);
    return i < (int)s.items.size() ? i : -1;
}

// the ⇱ / ⇲ button of a row (same rect setupPaint draws)
bool popHit(const Setup& s, float x) { return x > s.listR.x + s.listR.w - 38 && x < s.listR.x + s.listR.w - 12; }

int setupDrop(Setup& s)
{
    float y = s.mouseY - s.listR.y + s.listScroll;
    int i = (int)std::floor(y / kSuRow + 0.5f);
    return std::clamp(i, 0, (int)s.items.size());
}

// a raised button on the popup body (zone level): Cubase's Show All / Reset All
void button(Canvas* k, CuRect r, const char* text, bool enabled, bool hot) { paintPaletteButton(k, r, text, enabled, hot, false); }

// list scrollbar, popup-list style (reference 2.12 c): 8 wide on the list's right edge, draggable
bool setupThumb(const Setup& s, CuRect& track, CuRect& thumb)
{
    float content = s.items.size() * kSuRow;
    if (content <= s.listR.h) return false;
    track = { s.listR.x + s.listR.w - 8, s.listR.y, 8, s.listR.h };
    float th = std::max(20.f, track.h * s.listR.h / content);
    thumb = { track.x, track.y + (track.h - th) * std::clamp(s.listScroll / (content - s.listR.h), 0.f, 1.f), track.w, th };
    return true;
}

void setupPaint(void* user, CuCanvas c)
{
    auto* s = static_cast<Setup*>(user);
    auto* k = reinterpret_cast<Canvas*>(c);
    ZoneHost& zh = *s->host;
    setupLayout(*s, k);
    CuRect b = k->bounds();
    // Cubase's palette popup (PopupPaletteFrame, reference 2.11 b): zone-coloured body, 59/61/62 border
    // with rounded corners (drawn last, over everything), header band in field colour
    k->fillRect(b, col(CU_COL_BACKGROUND), kPaletteRad);
    paintPaletteHeader(k, T("Set up Tabs", "设置标签"), s->closeR, s->hotBtn == 1);

    // rows
    k->pushClip(s->listR);
    for (int i = 0; i < (int)s->items.size(); ++i) {
        if (s->dragging && i == s->press) continue;
        auto& it = s->items[i];
        float y = s->listR.y + i * kSuRow - s->listScroll;
        CuRect r{ s->listR.x, y, s->listR.w - 8, kSuRow };
        bool off = zh.p.l.hidden.count(it.id) > 0;
        bool hot = i == s->hot && !s->dragging;
        if (hot) k->fillRect(r, col(CU_COL_ROW_HOVER), 3);
        CuColor tc = ink(hot ? col(CU_COL_ROW_HOVER) : col(CU_COL_BACKGROUND), .8f);
        CuRect box{ r.x + 6, y + (kSuRow - 18) / 2, 18, 18 };
        k->strokeRect(box, it.native ? col(CU_COL_TEXT_DISABLED) : tc, 2, 1.5f);
        if (!off) k->icon(box, G("checkmarkIcon"), it.native ? col(CU_COL_TEXT_DISABLED) : tc, 13);
        float nx = box.x + 18 + 10;
        float tagW = it.native ? k->measure(T("Cubase tab", "独立"), CU_FONT_SMALL) + 10 : 0;
        k->text({ nx, y, r.x + r.w - nx - 36 - tagW, kSuRow }, it.title.c_str(), CU_FONT_LABEL,
                off ? col(CU_COL_TEXT_DIM) : tc, CU_ALIGN_LEFT);
        if (it.native) {
            CuRect tr{ r.x + r.w - 34 - tagW, y + 9, tagW, kSuRow - 18 };
            k->strokeRect(tr, col(CU_COL_ACCENT), 3, 1);
            k->text(tr, T("Cubase tab", "独立"), CU_FONT_SMALL, col(CU_COL_ACCENT), CU_ALIGN_CENTER);
        }
        // Always show the pop-out button so users can find it without hovering; idle/hover use
        // TEXT_DIM/TEXT (no unboxed Cubase row-button capture exists; popped stays ACCENT).
        CuRect pr{ r.x + r.w - 30, y + 5, 26, kSuRow - 10 };
        bool popHot = hot && s->hotPart == 2;
        if (popHot) k->strokeRect(pr, col(CU_COL_DIVIDER), kRad, 1);
        CuColor pc = it.native ? col(CU_COL_ACCENT)
                   : popHot ? col(CU_COL_TEXT) : col(CU_COL_TEXT_DIM);
        k->icon(pr, G(it.native ? "arrowBottomLeftIcon" : "arrowTopRightIcon"), pc, 12);
    }
    if (s->dragging && s->press >= 0 && s->press < (int)s->items.size()) {
        int at = s->dropAt;
        float ly = s->listR.y + at * kSuRow - s->listScroll;
        k->fillRect({ s->listR.x + 2, ly - 1, s->listR.w - 12, 2 }, col(CU_COL_ACCENT), 1);
        float gy = std::clamp(s->mouseY - kSuRow / 2, s->listR.y, s->listR.y + s->listR.h - kSuRow);
        k->fillRect({ s->listR.x, gy, s->listR.w - 8, kSuRow }, alpha(col(CU_COL_ROW_HOVER), 220), 3);
        k->text({ s->listR.x + 34, gy, s->listR.w - 50, kSuRow }, s->items[s->press].title.c_str(), CU_FONT_LABEL,
                ink(col(CU_COL_ROW_HOVER), .8f), CU_ALIGN_LEFT);
    }
    k->popClip();
    // list scrollbar: divider-coloured track, light thumb
    CuRect track, thumb;
    if (setupThumb(*s, track, thumb)) {
        k->fillRect(track, col(CU_COL_DIVIDER), 0);
        k->fillRect(thumb, col(CU_COL_SCROLLBAR_THUMB_HI), 0);
    }

    k->line({ kSuPad, s->presetR.y - 5.5f }, { b.w - kSuPad, s->presetR.y - 5.5f }, col(CU_COL_DIVIDER), 1);
    // Preset menu: field fill, divider outline
    k->fillRect(s->presetR, col(CU_COL_FIELD), kRad);
    k->strokeRect(s->presetR, s->hotBtn == 2 ? col(CU_COL_TEXT_DIM) : col(CU_COL_DIVIDER), kRad, 1);
    k->text({ s->presetR.x + 10, s->presetR.y, s->presetR.w - 40, s->presetR.h }, "Preset", CU_FONT_LABEL, col(CU_COL_TEXT), CU_ALIGN_LEFT);
    k->icon({ s->presetR.x + s->presetR.w - 26, s->presetR.y, 20, s->presetR.h }, G("popupArrowIcon"), col(CU_COL_TEXT), 10);
    button(k, s->allR, T("Show All", "显示全部"), anyLoaded(zh, zh.p.l.hidden), s->hotBtn == 3);
    button(k, s->resetR, T("Reset All", "重置全部"), !isDefaultLayout(zh), s->hotBtn == 4);

    k->strokeRect(b, col(CU_COL_POPUP_BORDER), kPaletteRad, 1);
}

void openPresetMenu(Canvas* k, Setup& s)
{
    ZoneHost* zh = s.host;
    std::vector<MenuItem> m;
    MenuItem def{ T("Default", "默认") };
    def.act = [zh] {
        Layout l;
        auto ts = zone::tabs(zh->zone);
        std::vector<std::pair<int, std::string>> d;
        for (auto& t : ts) if (t.canvas) d.push_back({ t.priority, t.id });
        std::sort(d.begin(), d.end());
        for (auto& x : d) l.order.push_back(x.second);
        applyLayout(*zh, l);
    };
    m.push_back(def);
    for (size_t i = 0; i < zh->p.presets.size(); ++i) {
        MenuItem it{ zh->p.presets[i].name };
        it.act = [zh, i] { if (i < zh->p.presets.size()) applyLayout(*zh, zh->p.presets[i].l); };
        m.push_back(it);
    }
    m.push_back({ "", "", false, false, false, true });
    MenuItem save{ T("Save Current Layout", "保存当前布局为预设") };
    save.act = [zh] {
        Preset p;
        p.name = std::string(T("Layout ", "布局 ")) + std::to_string(zh->p.presets.size() + 1);
        p.l = zh->p.l;
        zh->p.presets.push_back(p);
        savePrefs();
        CU_LOGI("tabs: preset '%s' saved", p.name.c_str());
    };
    m.push_back(save);
    openMenu(k->hwnd(), toScreen(k, s.presetR.x, s.presetR.y + s.presetR.h), std::move(m), false, toScreen(k, 0, s.presetR.y).y, zh->zone);
}

void moveInOrder(ZoneHost& zh, const std::string& id, int target, const std::vector<Item>& items)
{
    int from = -1;
    for (int i = 0; i < (int)items.size(); ++i) if (items[i].id == id) from = i;
    if (from < 0 || target == from || target == from + 1) return;
    std::vector<std::string> vis;
    for (auto& i : items) if (i.id != id) vis.push_back(i.id);
    int t = target > from ? target - 1 : target;
    auto& order = zh.p.l.order;
    order.erase(std::remove(order.begin(), order.end(), id), order.end());
    size_t at = t < (int)vis.size() ? std::find(order.begin(), order.end(), vis[t]) - order.begin()
                                    : (std::find(order.begin(), order.end(), vis.back()) - order.begin()) + 1;
    order.insert(order.begin() + std::min(at, order.size()), id);
    savePrefs();
    changed(zh.zone);
}

void setupMouse(void* user, CuCanvas c, const CuMouseEvent* e)
{
    auto* s = static_cast<Setup*>(user);
    auto* k = reinterpret_cast<Canvas*>(c);
    ZoneHost& zh = *s->host;
    CuPoint p = e->pos;
    switch (e->kind) {
    case CU_MOUSE_WHEEL:
        s->listScroll -= e->wheelY * kSuRow;
        k->invalidate();
        return;
    case CU_MOUSE_MOVE: {
        s->mouseY = p.y;
        if (s->thumbDrag) {
            CuRect tr, th;
            if (setupThumb(*s, tr, th)) {
                float range = s->items.size() * kSuRow - s->listR.h;
                s->listScroll = s->thumbScroll0 + (p.y - s->thumbY0) * range / std::max(1.f, tr.h - th.h);
                k->invalidate();
            }
            return;
        }
        if (s->press >= 0) {
            if (!s->dragging && std::fabs(p.y - s->pressY) >= 4) s->dragging = true;
            if (s->dragging) {
                if (p.y < s->listR.y + 12) s->listScroll -= 6; else if (p.y > s->listR.y + s->listR.h - 12) s->listScroll += 6;
                s->dropAt = setupDrop(*s);
                k->invalidate();
            }
            return;
        }
        int row = setupRowAt(*s, p);
        int part = row >= 0 ? (popHit(*s, p.x) ? 2 : 1) : 0;
        int btn = inR(s->closeR, p) ? 1 : inR(s->presetR, p) ? 2 : inR(s->allR, p) ? 3 : inR(s->resetR, p) ? 4 : 0;
        if (row != s->hot || part != s->hotPart || btn != s->hotBtn) { s->hot = row; s->hotPart = part; s->hotBtn = btn; k->invalidate(); }
        return;
    }
    case CU_MOUSE_LEAVE:
        if (s->press < 0) { s->hot = -1; s->hotBtn = 0; k->invalidate(); }
        return;
    case CU_MOUSE_DOWN:
    case CU_MOUSE_DOUBLE: {
        if (e->buttons != CU_BUTTON_LEFT) return;
        if (inR(s->closeR, p)) { k->closePopup(); return; }
        if (inR(s->presetR, p)) { openPresetMenu(k, *s); return; }
        if (inR(s->allR, p)) {
            if (anyLoaded(zh, zh.p.l.hidden)) {
                for (auto& t : zone::tabs(zh.zone)) if (t.canvas) zh.p.l.hidden.erase(t.id);
                savePrefs(); changed(zh.zone);
            }
            return;
        }
        if (inR(s->resetR, p)) {
            if (!isDefaultLayout(zh)) {
                Layout l;
                auto ts = zone::tabs(zh.zone);
                std::vector<std::pair<int, std::string>> d;
                for (auto& t : ts) if (t.canvas) d.push_back({ t.priority, t.id });
                std::sort(d.begin(), d.end());
                for (auto& x : d) l.order.push_back(x.second);
                applyLayout(zh, l);
            }
            return;
        }
        if (CuRect tr, th; setupThumb(*s, tr, th) && inR(tr, p)) {   // list scrollbar: drag the thumb, page on the track
            if (inR(th, p)) { s->thumbDrag = true; s->thumbY0 = p.y; s->thumbScroll0 = s->listScroll; k->captureMouse(true); }
            else { s->listScroll += (p.y < th.y ? -1 : 1) * s->listR.h; k->invalidate(); }
            return;
        }
        int row = setupRowAt(*s, p);
        if (row < 0) return;
        if (popHit(*s, p.x)) {                                // pop out / back
            setPopped(zh, s->items[row].id, !s->items[row].native);
            return;
        }
        s->press = row; s->pressId = s->items[row].id; s->pressY = s->mouseY = p.y; s->dragging = false; s->dropAt = row;
        k->captureMouse(true);
        return;
    }
    case CU_MOUSE_UP: {
        if (s->thumbDrag) { s->thumbDrag = false; k->captureMouse(false); k->invalidate(); return; }
        if (s->press < 0) { k->captureMouse(false); return; }
        // take the state first, then release (the item list may have changed meanwhile)
        std::string id = s->pressId;
        bool dragged = s->dragging;
        int dropAt = s->dropAt;
        s->press = -1; s->pressId.clear(); s->dragging = false;
        k->captureMouse(false);
        auto items = allItems(zh);
        auto it = std::find_if(items.begin(), items.end(), [&](const Item& i) { return i.id == id; });
        if (it == items.end()) { k->invalidate(); return; }
        if (dragged) moveInOrder(zh, id, std::clamp(dropAt, 0, (int)items.size()), items);
        else if (!it->native) {                        // click = show / hide, like Cubase
            if (zh.p.l.hidden.count(id)) zh.p.l.hidden.erase(id); else zh.p.l.hidden.insert(id);
            savePrefs();
            changed(zh.zone);
        }
        k->invalidate();
        return;
    }
    case CU_MOUSE_CAPTURE_LOST:
        s->press = -1; s->pressId.clear(); s->dragging = false; s->thumbDrag = false;
        k->invalidate();
        return;
    default: return;
    }
}

void setupDestroyed(void* user, CuCanvas) { delete static_cast<Setup*>(user); }

void openSetup(HostView& v, POINT at, bool rightAligned)
{
    ZoneHost* zh = v.host;
    if (zh->setup) zh->setup->closePopup();
    auto* s = new Setup;
    s->host = zh;
    s->view = &v;
    auto b = std::make_shared<CanvasBinding>();
    b->owner = "cubays";
    b->zone = zh->zone;
    b->cls.user = s;
    b->cls.paint = setupPaint;
    b->cls.mouse = setupMouse;
    b->cls.destroyed = setupDestroyed;
    auto* k = new Canvas(b);
    POINT mon{ rightAligned ? at.x - 1 : at.x, at.y };
    float sc = Canvas::monitorScaleForPoint(mon);
    int pw = (int)std::lround(kSuW * sc), ph = (int)std::lround(setupHeight(allItems(*zh).size()) * sc);
    MONITORINFO mi{ sizeof mi };
    GetMonitorInfoW(MonitorFromPoint(mon, MONITOR_DEFAULTTONEAREST), &mi);
    RECT wa = mi.rcWork;
    int x = std::clamp<int>(rightAligned ? at.x - pw : at.x, wa.left, std::max<int>(wa.left, wa.right - pw));
    int y;
    if (topAnchored(*zh)) {
        // Right / Left Zone are top-anchored: open downward, flip upward only if it will not fit below.
        y = (at.y + ph + 4 <= wa.bottom) ? (at.y + 4) : std::max<int>(wa.top, at.y - ph - 4);
    } else {
        // Lower Zone is bottom-anchored: open upward, like Cubase.
        y = (at.y - ph - 4 >= wa.top) ? (at.y - ph - 4) : std::min<int>(at.y + 4, wa.bottom - ph);
    }
    zh->setup = k;
    if (!k->attachPopup(v.self->hwnd(), { x, y, x + pw, y + ph }, [zh, k] { if (zh->setup == k) zh->setup = nullptr; k->release(); })) {
        zh->setup = nullptr;
        k->release();
    }
}

void refreshSetup(ZoneHost& zh)
{
    if (!zh.setup || !zh.setup->hwnd()) return;
    RECT r; GetWindowRect(zh.setup->hwnd(), &r);
    float sc = zh.setup->scale();
    int ph = (int)std::lround(setupHeight(allItems(zh).size()) * sc);
    if (ph != r.bottom - r.top) {
        int newTop = topAnchored(zh) ? r.top : (r.bottom - ph);
        if (topAnchored(zh)) {
            MONITORINFO mi{ sizeof mi };
            if (GetMonitorInfoW(MonitorFromWindow(zh.setup->hwnd(), MONITOR_DEFAULTTONEAREST), &mi) &&
                newTop + ph > mi.rcWork.bottom) {
                newTop = std::max<int>(mi.rcWork.top, mi.rcWork.bottom - ph);
            }
        }
        SetWindowPos(zh.setup->hwnd(), nullptr, r.left, newTop, r.right - r.left, ph, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    zh.setup->invalidate();
}

// Scheme A (on-demand host tab, every zone but the Lower Zone): register the zone's host tab only while at least one
// canvas tab is assigned to that zone; unregister cleanly when empty, so the zone stays stock otherwise.
void syncHost(ZoneHost& zh)
{
    if (zh.syncing || &zh == &g_lower) return;
    zh.syncing = true;
    bool want = false;
    for (const auto& t : zone::tabs(zh.zone)) {
        if (t.canvas) { want = true; break; }
    }
    if (want && !zh.registered) {
        zh.registered = true;
        CuZoneTabDesc d{};
        d.id = zh.hostId;
        d.title = L"Cubays";
        d.icon = zh.zone == CU_ZONE_RIGHT ? "pluginIcon" : nullptr;   // Left Zone strips have no icon mode
        d.priority = zh.priority;
        d.canvas = &zh.hostCls;
        if (zone::registerNativeIn(zh.zone, d, "cubays") != 0)
            zh.registered = false;
    } else if (!want && zh.registered) {
        zh.registered = false;
        if (zh.setup) zh.setup->closePopup();
        for (auto* v : std::set<HostView*>(zh.views)) {
            if (!zh.views.count(v)) continue;
            for (auto ids = v->kids; auto& [id, kc] : ids) {
                if (!zh.views.count(v)) break;
                dropKid(*v, id);
            }
        }
        zone::unregisterTab(zh.hostId);
    }
    zh.syncing = false;
}

void shutdownHost(ZoneHost& zh)
{
    if (zh.setup) zh.setup->closePopup();
    for (auto* v : std::set<HostView*>(zh.views)) {
        if (!zh.views.count(v)) continue;
        for (auto ids = v->kids; auto& [id, kc] : ids) {
            if (!zh.views.count(v)) break;
            dropKid(*v, id);
        }
    }
    zh.registered = false;
}

} // namespace

// ------------------------------------------------------------------ public
void paintPaletteHeader(Canvas* k, const char* title, CuRect closeR, bool closeHot)
{
    CuRect b = k->bounds();
    // title tab, double rule, close cross (Cubase's Set up Tabs header)
    float tw = k->measure(title, CU_FONT_LABEL) + 24;
    k->pushClip({ tw, 0, b.w - tw, kPaletteHead });         // band: only the popup's top-right corner rounds
    k->fillRect({ tw - 2 * kPaletteRad, 0, b.w - tw + 2 * kPaletteRad, kPaletteHead + 2 * kPaletteRad }, col(CU_COL_FIELD), kPaletteRad);
    k->popClip();
    k->line({ tw - 0.5f, 0 }, { tw - 0.5f, kPaletteHead + 1 }, col(CU_COL_POPUP_BORDER), 1);   // tab: right and bottom
    k->line({ 0, kPaletteHead + 0.5f }, { tw, kPaletteHead + 0.5f }, col(CU_COL_POPUP_BORDER), 1);  // (top / left: the frame)
    k->text({ 12, 0, tw - 12, kPaletteHead }, title, CU_FONT_LABEL, ink(col(CU_COL_BACKGROUND), .8f), CU_ALIGN_LEFT);
    k->line({ tw, kPaletteHead - 0.5f }, { b.w, kPaletteHead - 0.5f }, col(CU_COL_POPUP_BORDER), 1);
    k->line({ tw + 10, 13.5f }, { closeR.x - 10, 13.5f }, col(CU_COL_POPUP_BORDER), 1);
    k->line({ tw + 10, 21.5f }, { closeR.x - 10, 21.5f }, col(CU_COL_POPUP_BORDER), 1);
    if (closeHot) k->fillRect(closeR, ink(col(CU_COL_FIELD), .05f), kRad);
    k->icon(closeR, G("crossIcon"), col(CU_COL_TEXT), 12);
}

void paintPaletteButton(Canvas* k, CuRect r, const char* text, bool enabled, bool hot, bool pressed)
{
    CuColor f = !enabled ? col(CU_COL_BUTTON_ZONE)
              : pressed ? ink(col(CU_COL_BACKGROUND), .25f)           // pressed = surface + 25 %
              : hot ? ink(col(CU_COL_BUTTON_ZONE), .05f) : col(CU_COL_BUTTON_ZONE);
    k->fillRect(r, f, kRad);
    k->strokeRect(r, col(CU_COL_DIVIDER), kRad, 1);
    k->text(r, text, CU_FONT_LABEL, enabled ? ink(f, .8f) : col(CU_COL_TEXT_DIM), CU_ALIGN_CENTER);
}

void start()
{
    loadPrefs();
    for (ZoneHost* h : g_hosts) h->hostCls = makeHostClass(h);

    CuZoneTabDesc d{};
    d.id = g_lower.hostId;
    d.title = L"Cubays";
    d.priority = g_lower.priority;
    d.canvas = &g_lower.hostCls;
    g_lower.registered = (zone::registerNativeIn(CU_ZONE_LOWER, d, "cubays") == 0);
    // The other host tabs are registered on demand (syncHost).
    for (ZoneHost* h : g_hosts) syncHost(*h);
}

void shutdown()
{
    for (ZoneHost* h : g_hosts) shutdownHost(*h);
}

// A light never changes the width, current tab or scroll position.
void lightChanged(uint32_t zone, const std::string& id, int32_t light)
{
    for (HostView* v : hostFor(zone).views)
        for (TabBox& t : v->tabs)
            if (t.id == id) {
                t.light = light;
                v->self->invalidate();
                break;
            }
}

void changed(uint32_t zone)
{
    ZoneHost& zh = hostFor(zone);
    if (zh.zone != zone) return;       // not a zone: nothing hosts it
    syncHost(zh);
    for (auto* v : std::set<HostView*>(zh.views)) {
        if (!zh.views.count(v)) continue;
        layout(*v);
        if (!zh.views.count(v)) continue;
        showSelected(*v);
        if (zh.views.count(v)) v->self->invalidate();
    }
    refreshSetup(zh);
}

void dropTab(uint32_t zone, const std::string& id)
{
    ZoneHost& zh = hostFor(zone);
    for (auto* v : std::set<HostView*>(zh.views))
        if (zh.views.count(v)) dropKid(*v, id);
}

bool wantsNative(uint32_t zone, const std::string& id)
{
    return hostFor(zone).p.l.popped.count(id) > 0;
}

} // namespace cucu::tabhost
