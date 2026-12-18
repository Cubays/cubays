#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "../src/modtext_logic.h"
#include "skinui.h"

namespace cucu::skinui {

namespace {

TextKeyFn g_textKey = nullptr;

std::string num(float v)
{
    char b[32];
    snprintf(b, sizeof b, "%g", v);
    return b;
}

// Strips NUL and XML 1.0 illegal control bytes (< 0x20 except \t, \n, \r).
std::string stripIllegalXmlChars(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') continue;
        out.push_back((char)c);
    }
    return out;
}

constexpr char kAsWritten = '\x01';      // leads text that must not go through Cubase's translator (see asWritten)

bool isAsWritten(const std::string& s) { return !s.empty() && s[0] == kAsWritten; }

// title= / tip= / units= / placeholder= text goes through Cubase's translator; non-ASCII text is written
// as an i18n key the translator hook answers with the real UTF-16 string. Text marked asWritten takes the
// key path even when it is ASCII, so the translator hook answers it and Cubase's own table never sees it.
std::string attr(const char* name, const std::string& raw)
{
    if (raw.empty()) return {};
    const bool asWritten = isAsWritten(raw);
    std::string v = stripIllegalXmlChars(raw);
    if (v.empty()) return {};
    bool translatable = !strcmp(name, "title") || !strcmp(name, "tip") || !strcmp(name, "units") ||
                        !strcmp(name, "placeholder");
    bool ascii = true;
    for (unsigned char c : v) ascii &= c < 0x80;
    const char* key = ((!ascii || asWritten) && translatable && g_textKey) ? g_textKey(v.c_str()) : nullptr;
    return std::string(" ") + name + "=\"" + esc(key ? std::string(key) : v) + "\"";
}

// Rough caption width in layout units: CJK glyphs about twice a Latin one.
float captionUnits(const std::string& s)
{
    float w = 0;
    for (size_t i = isAsWritten(s) ? 1 : 0; i < s.size();) {
        unsigned char ch = (unsigned char)s[i];
        int len = ch < 0x80 ? 1 : ch < 0xE0 ? 2 : ch < 0xF0 ? 3 : 4;
        w += len >= 3 ? 0.53f : 0.27f;     // measured in the Settings page: ~13 px CJK, ~6.5 px Latin, unit ~24 px
        i += len;
    }
    return w;
}

std::string pushSwitch(const Button& b, const char* posture)
{
    float u = b.units > 0 ? b.units
            : b.title.empty() ? 1.f
            : std::ceil(captionUnits(b.title) + (b.icon.empty() ? 1.f : 1.75f));
    return std::string(b.onOff ? "<onoff-switch" : "<push-switch") + attr("name", b.value) + attr("title", b.title) + attr("symbol", b.icon) +
           attr("tip", b.tip) + " unit-size=\"" + num(u) + ",1\"" + (posture ? std::string(" posture=\"") + posture + "\"" : "") +
           " resizable=\"none\"/>\n";
}

} // namespace

void setTextKey(TextKeyFn fn) { g_textKey = fn; }

std::string asWritten(const std::string& s) { return s.empty() ? s : std::string(1, kAsWritten) + s; }

// Cubase parses skin fragments with expat reading the bytes as Latin-1, so raw
// UTF-8 turns into mojibake. Character references are decoded to the real code
// point whatever the input encoding is: everything outside ASCII goes out as &#x..;
std::string esc(const std::string& s)
{
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x80) {
            int len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
            uint32_t cp = len == 4 ? c & 0x07 : len == 3 ? c & 0x0F : len == 2 ? c & 0x1F : 0xFFFD;
            for (int k = 1; k < len; ++k) {
                unsigned char t = i + k < s.size() ? (unsigned char)s[i + k] : 0;
                if ((t & 0xC0) != 0x80) { cp = 0xFFFD; len = k; break; }
                cp = (cp << 6) | (t & 0x3F);
            }
            char b[16];
            snprintf(b, sizeof b, "&#x%X;", cp);
            o += b;
            i += len;
            continue;
        }
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') {
            ++i;
            continue;
        }
        switch (c) {
        case '&': o += "&amp;"; break;
        case '<': o += "&lt;"; break;
        case '>': o += "&gt;"; break;
        case '"': o += "&quot;"; break;
        case '\n': o += "&#10;"; break;
        case '\r': o += "&#13;"; break;
        case '\t': o += "&#9;"; break;
        default: o += (char)c;
        }
        ++i;
    }
    return o;
}

static std::string tool(const Button& b)
{
    // An empty slot keeps the columns of a list aligned when one row lacks a button.
    if (b.value.empty()) return "<view unit-size=\"1,1\" resizable=\"none\"/>\n";
    return pushSwitch(b, nullptr);
}

// Plain header: native title at the left, tools at the right.
static std::string titleHeader(const std::string& title, const std::vector<Button>& tools)
{
    std::string x = "<section-header" + attr("title", title);
    if (tools.empty()) return x + "/>\n";
    x += ">\n";
    for (auto& t : tools) x += tool(t);
    return x + "</section-header>\n";
}

// Text sized to its caption. auto-size has no effect on text-title (seen in 16.0.5),
// so the width is the estimate; `lead` = units in front of the text (a disclosure arrow).
static std::string fittedText(const char* element, const std::string& text, float boldFactor,
                              const std::string& extraAttrs = {}, float lead = 0)
{
    if (text.empty()) return {};
    float u = std::ceil((lead + captionUnits(text) * boldFactor + 0.4f) * 4) / 4;
    return std::string("<") + element + extraAttrs + attr("title", text) + " unit-size=\"" + num(u) +
           ",1\" resizable=\"none\"/>\n";
}

std::string Page::closing() const
{
    if (!open_) return {};
    return std::string("</section-content>\n</") + open_ + ">\n" + (openShown_ ? "</exposure>\n" : "");
}

void Page::openSection(const char* element, const std::string& headerXml, const char* expanded, const std::string& showWhen,
                       const std::string& elementAttrs)
{
    body_ += closing();
    if (!showWhen.empty()) body_ += "<exposure" + attr("name", showWhen) + ">\n";
    body_ += std::string("<") + element + elementAttrs + ">\n";
    if (expanded) body_ += std::string("<property name=\"initiallyExpanded\" value=\"") + expanded + "\"/>\n";
    body_ += headerXml;
    body_ += "<section-content>\n";
    open_ = element;
    openShown_ = !showWhen.empty();
}

Page& Page::section(const std::string& title, const std::vector<Button>& tools)
{
    openSection("section-group", titleHeader(title, tools), nullptr, {}, {});
    return *this;
}

Page& Page::expandSection(const std::string& title, const std::vector<Button>& tools, bool expanded)
{
    // Same shape as Cubase's "Audio Broadcast Wave Information" / "Control Room Setup".
    openSection("expand-section", titleHeader(title, tools), expanded ? "true" : "false", {}, {});
    return *this;
}

Page& Page::expandRow(const Header& h, bool expanded, const std::string& showWhen)
{
    // Custom header content, as in settings.xml "Color Scheme": one row container.
    // A title-less header loses expand-section's own disclosure arrow and click, so
    // the section's open state lives in a value (expand-section name=, as the plug-in
    // manager's "showPluginInfo") and the row starts with an expand-heading bound to it:
    // Cubase's own arrow + caption that toggles that value.
    // Title and subtitle are a mod's name and author: shown as written, not through Cubase's translation table.
    const std::string title = asWritten(h.title), subtitle = asWritten(h.subtitle);
    std::string x = "<section-header>\n<container>\n<flow-layout preset=\"row\"/>\n";
    if (!h.openValue.empty())
        x += fittedText("expand-heading", title, 1.05f, attr("name", h.openValue), 0.75f);
    else
        x += fittedText("text-title-bold", title, 1.05f);
    x += fittedText("text-title", subtitle, 1.f);
    x += "<adaptive-spacer/>\n";
    if (!h.trailing.empty())
        x += "<locale title-display-text-just=\"right\">\n<text-title" + attr("title", h.trailing) +
             " unit-size=\"" + num(h.trailingUnits) + ",1\" resizable=\"none\"/>\n</locale>\n";
    for (auto& t : h.tools) x += tool(t);
    x += "</container>\n</section-header>\n";
    if (!h.openValue.empty()) openSection("expand-section", x, nullptr, showWhen, attr("name", h.openValue));
    else openSection("expand-section", x, expanded ? "true" : "false", showWhen, {});
    return *this;
}

Page& Page::search(const std::string& value, const std::string& tip, const std::string& placeholder)
{
    // MediaBay / Key Commands search field; always-update = report every keystroke.
    const std::string& ph = placeholder.empty() ? tip : placeholder;
    body_ += "<text-search" + attr("name", value) + attr("tip", tip) + attr("placeholder", ph) + " focus=\"always-update\"/>\n";
    return *this;
}

Page& Page::textDisplay(const std::string& value, const std::string& title)
{
    body_ += "<text-display" + attr("name", value) + attr("title", title) + "/>\n";
    return *this;
}

Page& Page::beginShow(const std::string& value) { body_ += "<exposure" + attr("name", value) + ">\n"; return *this; }
Page& Page::endShow() { body_ += "</exposure>\n"; return *this; }

Page& Page::toggle(const std::string& value, const std::string& title, const std::string& tip)
{
    body_ += "<toggle-switch" + attr("name", value) + attr("title", title) + attr("tip", tip) + "/>\n";
    return *this;
}

Page& Page::toggleBold(const std::string& value, const std::string& title, const std::string& tip)
{
    body_ += "<toggle-switch-bold" + attr("name", value) + attr("title", title) + attr("tip", tip) + "/>\n";
    return *this;
}

Page& Page::checkBox(const std::string& value, const std::string& title, const std::string& tip)
{
    body_ += "<check-box" + attr("name", value) + attr("title", title) + attr("tip", tip) + "/>\n";
    return *this;
}

Page& Page::choice(const std::string& value, const std::string& label, const std::string& opt0, const std::string& opt1,
                   const std::string& tip)
{
    // Exact native pattern from Cubase 16 settings.xml ("Processing Precision"):
    // label at left, adaptive spacer, radio-group-container holding two joined equal-width on-switches.
    float btnU = std::ceil(std::max(captionUnits(opt0), captionUnits(opt1)) + 1.1f);
    if (btnU < 3.5f) btnU = 3.5f;
    body_ += "<container>\n<flow-layout preset=\"row\"/>\n";
    body_ += fittedText("text-title", label, 1.f);
    body_ += "<adaptive-spacer/>\n";
    body_ += "<radio-group-container" + attr("name", value) + ">\n<container>\n<flow-layout dir=\"horizontal\"/>\n";
    body_ += "<locale unit-size=\"" + num(btnU) + ",1\">\n";
    body_ += "<on-switch posture=\"row|left\"" + attr("title", opt0) + attr("tip", tip) + " resizable=\"none\"/>\n";
    body_ += "<on-switch posture=\"row|right\"" + attr("title", opt1) + attr("tip", tip) + " resizable=\"none\"/>\n";
    body_ += "</locale>\n</container>\n</radio-group-container>\n</container>\n";
    return *this;
}

Page& Page::choice(const std::string& value, const std::string& label, const std::vector<std::string>& options,
                   const std::string& tip)
{
    if (options.size() == 2) return choice(value, label, options[0], options[1], tip);
    if (options.size() < 2) return *this;
    // audioexport.xml "ExportRangeType": row|left, row (middle ones), row|right
    float btnU = 3.5f;
    for (auto& o : options) btnU = std::max(btnU, std::ceil(captionUnits(o) + 1.1f));
    body_ += "<container>\n<flow-layout preset=\"row\"/>\n";
    body_ += fittedText("text-title", label, 1.f);
    body_ += "<adaptive-spacer/>\n";
    body_ += "<radio-group-container" + attr("name", value) + ">\n<container>\n<flow-layout dir=\"horizontal\"/>\n";
    body_ += "<locale unit-size=\"" + num(btnU) + ",1\">\n";
    for (size_t i = 0; i < options.size(); ++i) {
        const char* posture = i == 0 ? "row|left" : i + 1 == options.size() ? "row|right" : "row";
        body_ += "<on-switch posture=\"" + std::string(posture) + "\"" + attr("title", options[i]) + attr("tip", tip) +
                 " resizable=\"none\"/>\n";
    }
    body_ += "</locale>\n</container>\n</radio-group-container>\n</container>\n";
    return *this;
}

Page& Page::valueBox(const std::string& value, const std::string& title, const std::string& tip,
                     const std::string& units)
{
    body_ += "<value-box" + attr("name", value) + attr("title", title) + attr("tip", tip) + attr("units", units) + "/>\n";
    return *this;
}

Page& Page::textEntry(const std::string& value, const std::string& title, const std::string& tip,
                      const std::string& placeholder)
{
    // Same element as settings.xml "ProjectInformationDetailView": <text-entry name title placeholder/>, in the
    // locale that gives its field the fixed width and left-aligned text there (without it the field shrinks to
    // the text it holds).
    body_ += "<locale value-display-unit-range=\"10,10\" value-display-text-just=\"left\">\n<text-entry" +
             attr("name", value) + attr("title", title) + attr("tip", tip) + attr("placeholder", placeholder) +
             "/>\n</locale>\n";
    return *this;
}

Page& Page::radioGroup(const std::string& value, const std::vector<std::string>& titles, const std::string& tip)
{
    if (titles.empty()) return *this;
    // Same shape as the Chord Track's "Select Mode" (chordtrack.xml): radio-group > vertical container > radio-buttons.
    body_ += "<radio-group" + attr("name", value) + ">\n<container attach=\"all\">\n<flow-layout dir=\"vertical\"/>\n";
    for (auto& t : titles) body_ += "<radio-button" + attr("title", t) + attr("tip", tip) + "/>\n";
    body_ += "</container>\n</radio-group>\n";
    return *this;
}

Page& Page::buttons(const std::vector<Button>& row)
{
    if (row.empty()) return *this;
    body_ += "<container>\n<flow-layout dir=\"horizontal\"/>\n";
    for (size_t i = 0; i < row.size(); ++i) {
        const char* posture = row.size() == 1 ? nullptr
                            : i == 0 ? "row|left|fence"
                            : i + 1 == row.size() ? "row|right" : "row|fence";
        body_ += pushSwitch(row[i], posture);
    }
    body_ += "<adaptive-spacer/>\n</container>\n";
    return *this;
}

Page& Page::heading(const std::string& text) { body_ += "<text-title-bold" + attr("title", text) + "/>\n"; return *this; }
Page& Page::label(const std::string& text)   { body_ += "<text-title" + attr("title", text) + "/>\n"; return *this; }
Page& Page::hint(const std::string& text)    { body_ += "<text-label" + attr("title", text) + "/>\n"; return *this; }
Page& Page::note(const std::string& text)    { body_ += "<text-label-block" + attr("title", modtext::prepareBlockText(text)) + "/>\n"; return *this; }
Page& Page::divider()                        { body_ += "<horiz-divider/>\n"; return *this; }

Page& Page::gap(float units)
{
    body_ += "<fixed-height-spacer unit-size=\"" + num(units) + "," + num(units) + "\"/>\n";
    return *this;
}

std::string Page::xml(const std::string& name, const std::string& scrollValue) const
{
    const std::string content = name + ".content";
    std::string x = "<skin>\n";
    // Same scroll wrapper as Cubase's own "ScrollContent" settings template. That one is
    // laid out by its page's flow-layout; ours is built standalone, where the template
    // root wraps the scrollview, so the scrollview follows that root like Cubase's own
    // standalone scroll templates do (SymbolPaletteCategorySelector: attach="all").
    // The view is made wider than the column (max-size 600 below) so the column already has the width it gets when the page
    // is shown: the text is wrapped at that width once, not once when the view is made and again when it is shown.
    x += "<template name=\"" + esc(name) + "\" view-style=\"allowStripping\">\n"
         "<scrollview style=\"transparent|vscroll|noscreencopy|adjusttargetwidth\" scrollbar-outside-width-reduction=\"2\""
         " scrollbar-opacity=\"1.0,0.3\" scrollbar-animation-time=\"0.25\" size=\"0,0,640,400\" attach=\"all\"" +
         (scrollValue.empty() ? std::string() : attr("vertical-value", scrollValue)) + ">\n"
         "<container pad=\"0,0,4,16\">\n"
         "<flow-layout preset=\"group-row\"><flow-item view=\"1\" sizing-prio=\"1\"/></flow-layout>\n"
         "<view name=\"" + esc(content) + "\" id=\"1\" max-size=\"600,*\"/>\n"
         "<adaptive-spacer/>\n"
         "</container>\n</scrollview>\n</template>\n";
    // Same column as e.g. "EditingGeneralSettingsView".
    x += "<template name=\"" + esc(content) + "\" view-style=\"allowStripping\">\n"
         "<locale unit-size=\"12,1\" title-display-text-just=\"left\">\n<container>\n"
         "<flow-layout preset=\"group-column\"/>\n";
    x += body_;
    x += closing();
    x += "</container>\n</locale>\n</template>\n</skin>\n";
    return x;
}

} // namespace cucu::skinui
