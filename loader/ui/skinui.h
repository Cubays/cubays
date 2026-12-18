#pragma once
#include <string>
#include <vector>

// Cubase-native UI templates: builders for skin XML made only of the widgets
// Cubase 16's own Settings pages use (section groups, toggle switches, push
// switches, text blocks, dividers). Cubase draws all of it, so colours, the
// accent colour, fonts, spacing, hover and focus follow the user's theme
// exactly - nothing is imitated. Controls bind by name= to values of the
// controller the view is built with (cb::skinCreateView).
namespace cucu::skinui {

std::string esc(const std::string& s);          // text for an XML attribute

// Non-ASCII title= / tip= text is written as the key this returns (CuHost::skinText);
// unset or NULL result = the text itself (only safe for ASCII).
using TextKeyFn = const char* (*)(const char* utf8);
void setTextKey(TextKeyFn fn);

// Text a mod supplied (its name, author): Cubase translates a title= / tip= that equals one of its own phrases
// ("Custom" -> "自定义"), so such text is marked to be shown as written. Pass the result where a title / tip /
// caption is taken; "" stays "". Without a text key (no translator hook) it is the text itself.
std::string asWritten(const std::string& s);

struct Button {
    std::string value;   // controller value bound by name=
    std::string title;   // caption; "" = icon only
    std::string icon;    // skin icon glyph name, e.g. "reloadIcon"; "" = none
    std::string tip;
    float units = 0;     // width in layout units; 0 = estimated from the caption
    bool onOff = false;  // latching onoff-switch (e.g. onOffIcon power button) instead of a push-switch
};

// One Settings-style page: a vertical scroll area holding a column of section
// groups, at most 600 px wide, laid out exactly like Cubase's ScrollContent.
class Page {
public:
    // Starts a titled section group. `tools` are icon buttons at the header's right.
    Page& section(const std::string& title, const std::vector<Button>& tools = {});
    // Starts a collapsible section (Cubase's expand-section: the header folds the
    // content away; plug-in manager "Plug-in Information", Control Room Setup).
    Page& expandSection(const std::string& title, const std::vector<Button>& tools = {}, bool expanded = false);

    // A list row: collapsible section whose header is laid out like Cubase's own
    // custom headers (Color Scheme): bold title, a regular-weight subtitle right after
    // it, then a right-aligned fixed-width cell and the tools. `showWhen` = on/off value
    // that hides the whole row (exposure), e.g. for search results.
    struct Header {
        std::string title;
        std::string subtitle;
        std::string trailing;
        float trailingUnits = 3;
        std::vector<Button> tools;   // a Button with an empty value is an empty slot of the same size
        std::string openValue;       // on/off value holding the open state (title becomes an expand-heading)
    };
    Page& expandRow(const Header& h, bool expanded = false, const std::string& showWhen = {});

    Page& search(const std::string& value, const std::string& tip = {}, const std::string& placeholder = {});   // text-search, live
    Page& textDisplay(const std::string& value, const std::string& title = {});                                  // text-display bound to a text value
    Page& beginShow(const std::string& value);       // the next block only while `value` is on (exposure)
    Page& endShow();
    Page& toggle(const std::string& value, const std::string& title, const std::string& tip = {});
    Page& toggleBold(const std::string& value, const std::string& title, const std::string& tip = {});
    Page& checkBox(const std::string& value, const std::string& title, const std::string& tip = {});
    // Mutually-exclusive 2-option row (Cubase's radio-group-container of two joined on-switches,
    // as in Settings > Audio System "Processing Precision"): binds to a 0/1 Binding::Value.
    Page& choice(const std::string& value, const std::string& label, const std::string& opt0, const std::string& opt1,
                 const std::string& tip = {});
    // The same with 2 or more joined on-switches (Export Audio's "Locators | Cycle Markers | Arranger"): binds to a
    // ranged int value 0..n-1.
    Page& choice(const std::string& value, const std::string& label, const std::vector<std::string>& options,
                 const std::string& tip = {});
    Page& valueBox(const std::string& value, const std::string& title, const std::string& tip = {},
                   const std::string& units = {});   // value-box on a ranged int value
    // text-entry on a text value, as Cubase's own Settings fields (Project Information, VST System Link "Computer
    // Name"): title at the left, the field after it; `placeholder` shows while the field is empty.
    Page& textEntry(const std::string& value, const std::string& title, const std::string& tip = {},
                    const std::string& placeholder = {});
    // radio-group on a ranged int value 0..n-1: Cubase's radio buttons, one per caption, in order.
    Page& radioGroup(const std::string& value, const std::vector<std::string>& titles, const std::string& tip = {});
    Page& buttons(const std::vector<Button>& row);   // one row, joined like Cubase's button groups
    Page& heading(const std::string& text);          // text-title-bold
    Page& label(const std::string& text);            // text-title, one line
    Page& hint(const std::string& text);             // text-label: dim italic placeholder line
    Page& note(const std::string& text);             // text-label-block, wraps
    Page& divider();
    Page& gap(float units = 0.5f);

    // "<skin>" fragment with two templates: `name` (the scrolling page) and
    // `name + ".content"` (the section column). `scrollValue` names an int value of the page's controller that the page's scroll
    // view keeps at its vertical scroll position (pixels) as it is scrolled; empty = not bound.
    std::string xml(const std::string& name, const std::string& scrollValue = {}) const;

private:
    void openSection(const char* element, const std::string& headerXml, const char* expanded, const std::string& showWhen,
                     const std::string& elementAttrs);
    std::string closing() const;

    std::string body_;
    const char* open_ = nullptr;     // element of the open section ("section-group" / "expand-section")
    bool openShown_ = false;         // the open section is wrapped in an exposure
};

} // namespace cucu::skinui
