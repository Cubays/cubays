#include "skinext_logic.h"
#include <algorithm>
#include <cctype>

namespace cucu::skinext::logic {

namespace {

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

bool isNameStart(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool isNameChar(char c)
{
    return isNameStart(c) || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == ':';
}

bool isAsciiXmlChar(unsigned char c)
{
    return c == '\t' || c == '\n' || c == '\r' || (c >= 0x20 && c <= 0x7E);
}

// Finds the closing '>' of a tag starting at `lt` ('<'), respecting quoted attribute values.
// Returns npos if unclosed or if an unexpected '<' appears inside the tag.
size_t findTagEnd(std::string_view s, size_t lt, size_t limit)
{
    if (lt >= limit || s[lt] != '<') return std::string_view::npos;
    char quote = 0;
    for (size_t i = lt + 1; i < limit; ++i) {
        char c = s[i];
        if (quote) {
            if (c == quote) quote = 0;
            else if (c == '<') return std::string_view::npos;
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        else if (c == '<') return std::string_view::npos;
        else if (c == '>') return i;
    }
    return std::string_view::npos;
}

// Skips <!-- ... -->, <? ... ?>, <![CDATA[ ... ]]>, or <!DOCTYPE ...> starting at `lt`.
// Returns index one past the construct, or npos if unclosed/invalid.
size_t skipSpecial(std::string_view s, size_t lt, size_t limit)
{
    if (lt + 1 >= limit || s[lt] != '<') return std::string_view::npos;
    if (s.substr(lt, 4) == "<!--") {
        size_t e = s.find("-->", lt + 4);
        return (e == std::string_view::npos || e + 3 > limit) ? std::string_view::npos : e + 3;
    }
    if (s.substr(lt, 9) == "<![CDATA[") {
        size_t e = s.find("]]>", lt + 9);
        return (e == std::string_view::npos || e + 3 > limit) ? std::string_view::npos : e + 3;
    }
    if (s[lt + 1] == '?') {
        size_t e = s.find("?>", lt + 2);
        return (e == std::string_view::npos || e + 2 > limit) ? std::string_view::npos : e + 2;
    }
    if (s[lt + 1] == '!') {
        size_t e = findTagEnd(s, lt, limit);
        return e == std::string_view::npos ? std::string_view::npos : e + 1;
    }
    return std::string_view::npos;
}

// Parses the tag name starting right after '<' (or "</"). Returns empty view if invalid.
std::string_view parseTagName(std::string_view s, size_t start, size_t limit)
{
    if (start >= limit || !isNameStart(s[start])) return {};
    size_t i = start + 1;
    while (i < limit && isNameChar(s[i])) ++i;
    return s.substr(start, i - start);
}

// Finds attribute `attrName` inside an opening tag slice `[lt, gt]` (inclusive of '>' at `gt`).
// Sets `valStart` / `valLen` to the attribute value range inside `s`.
bool findAttr(std::string_view s, size_t lt, size_t gt, std::string_view attrName,
              size_t& valStart, size_t& valLen)
{
    std::string_view tag = parseTagName(s, lt + 1, gt);
    if (tag.empty()) return false;
    size_t i = lt + 1 + tag.size();
    while (i < gt) {
        while (i < gt && (isSpace(s[i]) || s[i] == '/')) ++i;
        if (i >= gt) break;
        size_t ns = i;
        while (i < gt && isNameChar(s[i])) ++i;
        std::string_view an = s.substr(ns, i - ns);
        while (i < gt && isSpace(s[i])) ++i;
        if (i >= gt || s[i] != '=') return false;
        ++i;
        while (i < gt && isSpace(s[i])) ++i;
        if (i >= gt || (s[i] != '"' && s[i] != '\'')) return false;
        char q = s[i++];
        size_t vs = i;
        while (i < gt && s[i] != q) ++i;
        if (i >= gt) return false;
        if (an == attrName) {
            valStart = vs;
            valLen = i - vs;
            return true;
        }
        ++i; // past closing quote
    }
    return false;
}

struct ElementSpan {
    size_t elemStart = std::string_view::npos;
    size_t elemEnd = std::string_view::npos;
    size_t innerStart = std::string_view::npos;
    size_t innerEnd = std::string_view::npos;
    bool   selfClosing = false;
};

// Finds the closing tag matching the opening element starting at `elemStart` within `[elemStart, limit)`.
bool parseElement(std::string_view s, size_t elemStart, size_t limit, ElementSpan& out)
{
    std::string_view tag = parseTagName(s, elemStart + 1, limit);
    if (tag.empty()) return false;
    size_t openEnd = findTagEnd(s, elemStart, limit);
    if (openEnd == std::string_view::npos) return false;

    out.elemStart = elemStart;
    // Check self-closing: last non-space char before '>' is '/'.
    size_t k = openEnd;
    while (k > elemStart + 1 && isSpace(s[k - 1])) --k;
    if (k > elemStart + 1 && s[k - 1] == '/') {
        out.selfClosing = true;
        out.elemEnd = openEnd + 1;
        out.innerStart = std::string_view::npos;
        out.innerEnd = std::string_view::npos;
        return true;
    }

    out.selfClosing = false;
    out.innerStart = openEnd + 1;
    int depth = 1;
    size_t i = openEnd + 1;
    while (i < limit) {
        size_t lt = s.find('<', i);
        if (lt == std::string_view::npos || lt >= limit) return false;
        if (lt + 1 >= limit) return false;
        if (s[lt + 1] == '!' || s[lt + 1] == '?') {
            size_t next = skipSpecial(s, lt, limit);
            if (next == std::string_view::npos) return false;
            i = next;
            continue;
        }
        if (s[lt + 1] == '/') {
            std::string_view cn = parseTagName(s, lt + 2, limit);
            size_t gt = findTagEnd(s, lt, limit);
            if (gt == std::string_view::npos) return false;
            if (cn == tag) {
                if (--depth == 0) {
                    out.innerEnd = lt;
                    out.elemEnd = gt + 1;
                    return true;
                }
            }
            i = gt + 1;
            continue;
        }
        std::string_view on = parseTagName(s, lt + 1, limit);
        size_t gt = findTagEnd(s, lt, limit);
        if (gt == std::string_view::npos) return false;
        if (on == tag) {
            size_t p = gt;
            while (p > lt + 1 && isSpace(s[p - 1])) --p;
            if (!(p > lt + 1 && s[p - 1] == '/')) ++depth;
        }
        i = gt + 1;
    }
    return false;
}

bool anchorHasOnlyTagName(std::string_view anchor)
{
    if (anchor.size() < 2 || anchor[0] != '<' || !isNameStart(anchor[1])) return false;
    for (size_t i = 2; i < anchor.size(); ++i)
        if (!isNameChar(anchor[i])) return false;
    return true;
}

} // namespace

bool validTemplateName(const char* name)
{
    if (!name || !*name) return false;
    size_t len = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p, ++len) {
        if (len >= 256) return false;
        unsigned char c = *p;
        if (c < 0x21 || c > 0x7E) return false;
        if (c == '<' || c == '>' || c == '"' || c == '\'' || c == '&') return false;
    }
    return len > 0;
}

bool validAnchor(const char* anchor)
{
    if (!anchor || anchor[0] != '<' || !isNameStart(anchor[1])) return false;
    size_t len = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(anchor); *p; ++p, ++len) {
        if (len >= 4096 || !isAsciiXmlChar(*p)) return false;
    }
    return true;
}

bool validXmlFragment(const char* xml)
{
    if (!xml || !*xml) return false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(xml); *p; ++p)
        if (!isAsciiXmlChar(*p)) return false;
    return true;
}

bool validViewName(std::string_view owner, const char* name)
{
    if (owner.empty() || !name || !*name) return false;
    std::string_view sv(name);
    if (sv.size() <= owner.size() + 1 || sv.size() > 256) return false;
    if (sv.compare(0, owner.size(), owner) != 0 || sv[owner.size()] != '.') return false;
    for (unsigned char c : sv) {
        if (c < 0x21 || c > 0x7E) return false;
        if (c == '<' || c == '>' || c == '"' || c == '\'' || c == '&' || c == '/' || c == '\\') return false;
    }
    return true;
}

bool isWellFormedXml(std::string_view xml)
{
    std::vector<std::string_view> stack;
    size_t i = 0;
    const size_t n = xml.size();
    bool sawElement = false;
    while (i < n) {
        size_t lt = xml.find('<', i);
        if (lt == std::string_view::npos) break;
        if (lt + 1 >= n) return false;
        if (xml[lt + 1] == '!' || xml[lt + 1] == '?') {
            size_t next = skipSpecial(xml, lt, n);
            if (next == std::string_view::npos) return false;
            i = next;
            continue;
        }
        if (xml[lt + 1] == '/') {
            std::string_view cn = parseTagName(xml, lt + 2, n);
            if (cn.empty()) return false;
            size_t p = lt + 2 + cn.size();
            while (p < n && isSpace(xml[p])) ++p;
            if (p >= n || xml[p] != '>') return false;
            if (stack.empty() || stack.back() != cn) return false;
            stack.pop_back();
            i = p + 1;
            continue;
        }
        std::string_view on = parseTagName(xml, lt + 1, n);
        if (on.empty()) return false;
        size_t gt = findTagEnd(xml, lt, n);
        if (gt == std::string_view::npos) return false;
        // Validate attribute syntax inside the opening tag.
        size_t p = lt + 1 + on.size();
        bool selfClose = false;
        while (p < gt) {
            if (isSpace(xml[p])) { ++p; continue; }
            if (xml[p] == '/') {
                ++p;
                while (p < gt && isSpace(xml[p])) ++p;
                if (p != gt) return false;
                selfClose = true;
                break;
            }
            if (!isNameStart(xml[p])) return false;
            while (p < gt && isNameChar(xml[p])) ++p;
            while (p < gt && isSpace(xml[p])) ++p;
            if (p >= gt || xml[p] != '=') return false;
            ++p;
            while (p < gt && isSpace(xml[p])) ++p;
            if (p >= gt || (xml[p] != '"' && xml[p] != '\'')) return false;
            char q = xml[p++];
            while (p < gt && xml[p] != q) ++p;
            if (p >= gt) return false;
            ++p;
        }
        sawElement = true;
        if (!selfClose) stack.push_back(on);
        i = gt + 1;
    }
    return sawElement && stack.empty();
}

bool isWellFormedFragment(std::string_view xml)
{
    if (xml.empty()) return false;
    std::string wrapped;
    wrapped.reserve(xml.size() + 17);
    wrapped.append("<_root_>");
    wrapped.append(xml);
    wrapped.append("</_root_>");
    return isWellFormedXml(wrapped);
}

std::vector<std::string> scanTemplateNames(std::string_view skinXml)
{
    std::vector<std::string> names;
    const size_t n = skinXml.size();
    size_t i = 0;
    while (i < n) {
        size_t lt = skinXml.find('<', i);
        if (lt == std::string_view::npos) break;
        if (lt + 1 >= n) break;
        if (skinXml[lt + 1] == '!' || skinXml[lt + 1] == '?') {
            size_t next = skipSpecial(skinXml, lt, n);
            if (next == std::string_view::npos) break;
            i = next;
            continue;
        }
        if (skinXml[lt + 1] == '/') {
            size_t gt = findTagEnd(skinXml, lt, n);
            if (gt == std::string_view::npos) break;
            i = gt + 1;
            continue;
        }
        std::string_view tag = parseTagName(skinXml, lt + 1, n);
        size_t gt = findTagEnd(skinXml, lt, n);
        if (gt == std::string_view::npos) break;
        if (tag == "template") {
            size_t vs = 0, vl = 0;
            if (findAttr(skinXml, lt, gt, "name", vs, vl) && vl > 0)
                names.emplace_back(skinXml.substr(vs, vl));
        }
        i = gt + 1;
    }
    return names;
}

std::string extractTemplate(std::string_view skinXml, std::string_view name)
{
    if (name.empty()) return {};
    const size_t n = skinXml.size();
    size_t i = 0;
    while (i < n) {
        size_t lt = skinXml.find('<', i);
        if (lt == std::string_view::npos) break;
        if (lt + 1 >= n) break;
        if (skinXml[lt + 1] == '!' || skinXml[lt + 1] == '?') {
            size_t next = skipSpecial(skinXml, lt, n);
            if (next == std::string_view::npos) break;
            i = next;
            continue;
        }
        if (skinXml[lt + 1] == '/') {
            size_t gt = findTagEnd(skinXml, lt, n);
            if (gt == std::string_view::npos) break;
            i = gt + 1;
            continue;
        }
        std::string_view tag = parseTagName(skinXml, lt + 1, n);
        size_t gt = findTagEnd(skinXml, lt, n);
        if (gt == std::string_view::npos) break;
        if (tag == "template") {
            size_t vs = 0, vl = 0;
            if (findAttr(skinXml, lt, gt, "name", vs, vl) && skinXml.substr(vs, vl) == name) {
                ElementSpan span;
                if (parseElement(skinXml, lt, n, span))
                    return std::string(skinXml.substr(span.elemStart, span.elemEnd - span.elemStart));
                return {};
            }
        }
        i = gt + 1;
    }
    return {};
}

bool renameTemplate(std::string& tmpl, std::string_view from, std::string_view to)
{
    if (tmpl.empty() || from.empty() || to.empty()) return false;
    std::string_view sv(tmpl);
    size_t lt = 0;
    while (lt < sv.size() && isSpace(sv[lt])) ++lt;
    if (lt >= sv.size() || sv[lt] != '<') return false;
    if (parseTagName(sv, lt + 1, sv.size()) != "template") return false;
    size_t gt = findTagEnd(sv, lt, sv.size());
    if (gt == std::string_view::npos) return false;
    size_t vs = 0, vl = 0;
    if (!findAttr(sv, lt, gt, "name", vs, vl) || sv.substr(vs, vl) != from) return false;
    tmpl.replace(vs, vl, to);
    return true;
}

std::string copyTemplateName(std::string_view templateName, uint64_t generation)
{
    std::string out("cubays.");
    out.append(templateName);
    out.push_back('.');
    out.append(std::to_string(generation));
    return out;
}

int applyOne(std::string& tmpl, std::string_view anchor, int32_t where, std::string_view xml)
{
    if (where < CU_SKIN_BEFORE || where > CU_SKIN_WRAP_ROW) return kBadArg;
    if (anchor.size() < 2 || anchor[0] != '<' || !isNameStart(anchor[1])) return kBadArg;
    if (xml.empty()) return kBadArg;
    for (unsigned char c : xml) if (!isAsciiXmlChar(c)) return kBadArg;

    // Locate the template body [bodyStart, bodyEnd).
    std::string_view sv(tmpl);
    size_t tStart = 0;
    while (tStart < sv.size() && isSpace(sv[tStart])) ++tStart;
    if (tStart >= sv.size() || sv[tStart] != '<' || parseTagName(sv, tStart + 1, sv.size()) != "template")
        return kNoAnchor;
    size_t tOpenEnd = findTagEnd(sv, tStart, sv.size());
    if (tOpenEnd == std::string_view::npos) return kNoAnchor;
    size_t bodyStart = tOpenEnd + 1;
    size_t bodyEnd = sv.rfind("</template>");
    if (bodyEnd == std::string_view::npos || bodyEnd < bodyStart) return kNoAnchor;

    // Scan opening elements inside the template body for the first anchor match (skipping comments and quotes).
    const bool bareTag = anchorHasOnlyTagName(anchor);
    size_t matchPos = std::string_view::npos;
    size_t i = bodyStart;
    while (i < bodyEnd) {
        size_t lt = sv.find('<', i);
        if (lt == std::string_view::npos || lt >= bodyEnd) break;
        if (lt + 1 >= bodyEnd) break;
        if (sv[lt + 1] == '!' || sv[lt + 1] == '?') {
            size_t next = skipSpecial(sv, lt, bodyEnd);
            if (next == std::string_view::npos) break;
            i = next;
            continue;
        }
        if (sv[lt + 1] == '/') {
            size_t gt = findTagEnd(sv, lt, bodyEnd);
            if (gt == std::string_view::npos) break;
            i = gt + 1;
            continue;
        }
        if (lt + anchor.size() <= bodyEnd && sv.compare(lt, anchor.size(), anchor) == 0) {
            bool boundaryOk = true;
            if (bareTag && lt + anchor.size() < bodyEnd) {
                char nextCh = sv[lt + anchor.size()];
                boundaryOk = isSpace(nextCh) || nextCh == '>' || nextCh == '/';
            }
            if (boundaryOk) {
                matchPos = lt;
                break;
            }
        }
        size_t gt = findTagEnd(sv, lt, bodyEnd);
        if (gt == std::string_view::npos) break;
        i = gt + 1;
    }

    if (matchPos == std::string_view::npos) return kNoAnchor;

    ElementSpan span;
    if (!parseElement(sv, matchPos, bodyEnd, span)) return kNoAnchor;

    if ((where == CU_SKIN_FIRST_CHILD || where == CU_SKIN_LAST_CHILD) && span.selfClosing)
        return kNoAnchor;

    if (!isWellFormedFragment(xml)) return kMergeFailed;

    std::string candidate = tmpl;
    switch (where) {
    case CU_SKIN_BEFORE:
        candidate.insert(span.elemStart, xml);
        break;
    case CU_SKIN_AFTER:
        candidate.insert(span.elemEnd, xml);
        break;
    case CU_SKIN_FIRST_CHILD:
        candidate.insert(span.innerStart, xml);
        break;
    case CU_SKIN_LAST_CHILD:
        candidate.insert(span.innerEnd, xml);
        break;
    case CU_SKIN_WRAP_ROW: {
        std::string wrapped;
        wrapped.reserve((span.elemEnd - span.elemStart) + xml.size() + 64);
        wrapped.append("<container>\n<flow-layout preset=\"row\"/>\n");
        wrapped.append(candidate.data() + span.elemStart, span.elemEnd - span.elemStart);
        wrapped.append("\n");
        wrapped.append(xml);
        wrapped.append("\n</container>");
        candidate.replace(span.elemStart, span.elemEnd - span.elemStart, wrapped);
        break;
    }
    default:
        return kBadArg;
    }

    if (!isWellFormedXml(candidate)) return kMergeFailed;
    tmpl = std::move(candidate);
    return kOk;
}

ComposeResult compose(const std::string& baseXml, std::string_view templateName,
                      std::string_view copyName, const std::vector<ExtSpec>& exts)
{
    ComposeResult res;
    if (baseXml.empty() || templateName.empty() || copyName.empty() || exts.empty())
        return res;

    std::vector<const ExtSpec*> ordered;
    ordered.reserve(exts.size());
    for (const auto& e : exts) ordered.push_back(&e);
    std::stable_sort(ordered.begin(), ordered.end(), [](const ExtSpec* a, const ExtSpec* b) {
        if (a->ownerOrder != b->ownerOrder) return a->ownerOrder < b->ownerOrder;
        return a->handle < b->handle;
    });

    std::string work = baseXml;
    for (const ExtSpec* e : ordered) {
        int rc = applyOne(work, e->anchor, e->where, e->xml);
        if (rc == kOk) res.applied.push_back(e->handle);
        else res.skipped.push_back({ e->handle, rc });
    }
    if (res.applied.empty()) return res;

    if (!renameTemplate(work, templateName, copyName)) return res;
    if (!isWellFormedXml(work)) return res;

    res.xml = "<skin>\n" + work + "\n</skin>\n";
    res.ok = true;
    return res;
}

int ViewSlotTable::registerView(const std::string& owner, const char* name, CuSkinViewFactory fn, void* user,
                                const std::function<bool(int slot)>& bindInHost,
                                int* slotOut, ViewRegOutcome* outcomeOut)
{
    if (slotOut) *slotOut = -1;
    if (outcomeOut) *outcomeOut = ViewRegOutcome::BadArg;
    if (!fn || !validViewName(owner, name)) return kBadArg;

    int reuse = -1;
    int freeSlot = -1;
    for (int i = 0; i < kMaxViewSlots; ++i) {
        const ViewSlot& s = slots[i];
        if (s.occupied) {
            if (s.name == name) {
                if (slotOut) *slotOut = i;
                if (s.burned) {
                    if (outcomeOut) *outcomeOut = ViewRegOutcome::PreviouslyRetired;
                    return kUnavailable;
                }
                if (s.active) {
                    if (outcomeOut) *outcomeOut = ViewRegOutcome::AlreadyActive;
                    return kBadArg;
                }
                reuse = i;
                break;
            }
        } else if (freeSlot < 0) {
            freeSlot = i;
        }
    }

    int slot = reuse >= 0 ? reuse : freeSlot;
    if (slot < 0) {
        if (outcomeOut) *outcomeOut = ViewRegOutcome::SlotLimit;
        return kUnavailable;
    }
    if (slotOut) *slotOut = slot;

    ViewSlot& s = slots[slot];
    if (reuse < 0) {
        bool bound = bindInHost && bindInHost(slot);
        if (!bound) {
            // Cubase's registerNamedView overwrites an existing entry and returns false, leaving Cubase
            // pointing `name` at this thunk slot (or a fault left its state unknown). Retire the slot
            // permanently so no second name can ever share it.
            s.occupied = true;
            s.burned = true;
            s.active = false;
            s.handle = 0;
            s.name = name;
            s.owner.clear();
            s.fn = nullptr;
            s.user = nullptr;
            if (outcomeOut) *outcomeOut = ViewRegOutcome::RetiredOnBindFail;
            return kUnavailable;
        }
        s.occupied = true;
        s.burned = false;
        s.name = name;
    }

    s.active = true;
    s.handle = nextHandle++;
    s.owner = owner;
    s.fn = fn;
    s.user = user;
    if (outcomeOut) *outcomeOut = ViewRegOutcome::Ok;
    return s.handle;
}

bool ViewSlotTable::unregisterView(const std::string& owner, int handle, std::string* nameOut)
{
    if (handle <= 0) return false;
    for (auto& s : slots) {
        if (s.active && s.handle == handle && s.owner == owner) {
            if (nameOut) *nameOut = s.name;
            s.active = false;
            s.handle = 0;
            s.owner.clear();
            s.fn = nullptr;
            s.user = nullptr;
            return true;
        }
    }
    return false;
}

void ViewSlotTable::deactivateOwner(const std::string& owner)
{
    if (owner.empty()) return;
    for (auto& s : slots) {
        if (s.active && s.owner == owner) {
            s.active = false;
            s.handle = 0;
            s.owner.clear();
            s.fn = nullptr;
            s.user = nullptr;
        }
    }
}

void ViewSlotTable::deactivateAll()
{
    for (auto& s : slots) {
        if (s.active) {
            s.active = false;
            s.handle = 0;
            s.owner.clear();
            s.fn = nullptr;
            s.user = nullptr;
        }
    }
}

bool ViewSlotTable::copyActive(int slot, std::string& ownerOut, std::string& nameOut,
                               CuSkinViewFactory& fnOut, void*& userOut) const
{
    if (slot < 0 || slot >= kMaxViewSlots) return false;
    const ViewSlot& s = slots[slot];
    if (!s.active || s.burned || !s.fn) return false;
    ownerOut = s.owner;
    nameOut = s.name;
    fnOut = s.fn;
    userOut = s.user;
    return true;
}

void DeclinedNodeStack::push(DeclinedNodeFrame& frame, const void* node) noexcept
{
    frame.node = node;
    frame.declined = false;
    frame.prev = top;
    top = &frame;
}

bool DeclinedNodeStack::markDeclined(const void* node) noexcept
{
    if (!node || !top || top->node != node) return false;
    top->declined = true;
    return true;
}

bool DeclinedNodeStack::pop(DeclinedNodeFrame& frame) noexcept
{
    for (DeclinedNodeFrame* p = top; p; p = p->prev) {
        if (p == &frame) {
            top = frame.prev;
            return frame.declined;
        }
    }
    return frame.declined;
}

void DeclinedNodeStack::clear() noexcept
{
    top = nullptr;
}

} // namespace cucu::skinext::logic
