// Core service "cubays.exp.view": the range of the Range Selection tool, in the project window and in the Key Editor
// (service_view_pointing.h). A view keeps one selection: with this tool a PRangeSelection, with one that selects objects
// another. The range it sets aside then is not looked at: nobody sees it.
#include <algorithm>
#include <array>
#include <iterator>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include "cubase.h"
#include "service_chain_internal.h"
#include "service_checks.h"
#include "service_view_internal.h"
#include "service_view_pointing.h"
#include "service_view_pointing_logic.h"
#include "symbols.h"

namespace cucu::service::view {

namespace {

using TimeFn    = void* (__fastcall*)(void* time, const void* domain, double value);
using EndTimeFn = void (__fastcall*)(void* time);
using TimesFn   = void (__fastcall*)(void* range, void* start, void* end);
using ValueFn   = double (__fastcall*)(void* time, const void* domain);
using RowFn     = uint8_t (__fastcall*)(void* range, int32_t row);

constexpr int32_t kSpan = 2;                                // PRangeSelection.state: 0 nothing, 1 clicked, not drawn yet
constexpr int kMostNodes = 200000;

struct {
    TimeFn      makeTime = nullptr;
    EndTimeFn   endTime = nullptr;
    TimesFn     times = nullptr;
    ValueFn     valueIn = nullptr;
    RowFn       hasRow = nullptr;
    const void* seconds = nullptr;
    void**      desktop = nullptr;
    int32_t offWindows = 0, offController = 0, offHead = 0, offUnits = 0, offViews = 0, offModel = 0, offCurrent = 0, offState = 0, offRows = 0, offEntries = 0, offEvent = 0,
            offContexts = 0, offContextList = 0, offScope = 0, offTrack = 0, offNode = 0, offChildren = 0, offOwner = 0, offFlags = 0, flagAttached = 0, vsCount = 0, vsAt = 0, vsPart = 0;
} a;

struct Time {
    Time() { a.makeTime(bytes.data(), a.seconds, 0); }
    ~Time() { a.endTime(bytes.data()); }
    double value() { return a.valueIn(bytes.data(), a.seconds); }
    std::array<void*, 16> bytes{};                          // more than it needs
};

std::vector<void*> itemsOf(void* list)                      // CmLinkedList: nodes of { next, item }
{
    std::vector<void*> items;
    for (void** node = cb::at<void**>(list, a.offHead); node; node = static_cast<void**>(node[0])) items.push_back(node[1]);
    return items;
}

void* drawn(void* view)
{
    void* model = cb::at(view, a.offModel);
    void* range = model ? cb::at(model, a.offCurrent) : nullptr;
    return range && cb::className(range) == "PRangeSelection" && cb::at<int32_t>(range, a.offState) == kSpan ? range : nullptr;
}

bool spanOf(void* range, double& start, double& end)
{
    Time from, to;
    a.times(range, from.bytes.data(), to.bytes.data());
    start = from.value();
    end = to.value();
    return end > start;
}

struct Tracks {                                             // MTrackEvent*
    std::vector<logic::TrackPlace> places;                  // from the top
    std::unordered_map<void*, void*> stacks;                // the one an instrument stack keeps its own parts on -> the stack
};
void addTracks(const std::vector<void*>& list, void* folder, Tracks& all)
{
    for (void* object : list) {
        void* event = arrange::eventOfObject(object);
        if (all.stacks.contains(event) || arrange::isBanned(object)) continue;
        all.places.push_back({ event, folder });
        if (!arrange::isFolder(object)) continue;
        if (void* own = arrange::midiTrackOf(object)) all.stacks.emplace(arrange::eventOfObject(own), event);
        addTracks(arrange::childrenOf(object), event, all);
    }
}

std::vector<logic::TrackRow> rowsOf(void* view, void* range, const Tracks& tracks)
{
    std::vector<logic::TrackRow> all;
    for (void* entry : listRows(view)) {
        void* event = entry ? cb::at(entry, a.offEvent) : nullptr;
        const auto stack = tracks.stacks.find(event);
        all.push_back({ stack == tracks.stacks.end() ? event : stack->second, a.hasRow(range, static_cast<int32_t>(all.size())) != 0 });
    }
    return all;
}

// The Key Editors in a window: each is a view somewhere in its tree, also the one in the Lower Zone.
void keyEditorsIn(void* window, std::vector<void*>& found)
{
    std::vector<void*> nodes{ cb::at(window, a.offNode) };
    for (size_t i = 0; i < nodes.size() && i < kMostNodes; ++i) {
        if (!nodes[i]) continue;
        void* view = cb::at(nodes[i], a.offOwner);
        if (view && cb::isTypeOfCached(view, "PKeyEditViewer") && (cb::at<uint32_t>(view, a.offFlags) & static_cast<uint32_t>(a.flagAttached))) found.push_back(view);
        void** children = cb::at<void**>(nodes[i], a.offChildren);
        const size_t count = cb::at<size_t>(nodes[i], a.offChildren + static_cast<int32_t>(sizeof(void*))) / sizeof(void*);
        if (children) nodes.insert(nodes.end(), children, children + count);
    }
}

std::vector<void*> keyEditors()
{
    std::vector<void*> found;
    void* project = projectWindow();
    if (!project || !*a.desktop) return found;
    for (void* window : itemsOf(static_cast<char*>(*a.desktop) + a.offWindows)) {
        void* c = controllerOf(window);
        if (logic::mayHoldEditor(window == project, c ? cb::className(c) : std::string())) keyEditorsIn(window, found);
    }
    return found;
}

// The MIDI parts it edits, IProjectObject*, the active one first.
std::vector<void*> editedBy(void* view)
{
    char* contexts = static_cast<char*>(view) + a.offContexts;
    std::vector<logic::EditedPart> shown;
    for (void* context : itemsOf(contexts + a.offContextList)) {
        void* part = context ? cb::vcall<void*>(context, a.vsPart) : nullptr;
        if (part && cb::isTypeOfCached(part, "MMidiPartEvent")) shown.push_back({ arrange::objectOfEvent(part), cb::at(context, a.offTrack) });
    }
    return logic::partsInScope(shown, cb::at<int32_t>(contexts, a.offScope));
}

std::unordered_set<void*> partsOf(void* project)
{
    std::unordered_set<void*> all;
    for (void* track : arrange::allTracks(project)) {
        if (arrange::isFolder(track)) continue;
        for (void* event : arrange::childrenOf(track)) all.insert(event);
    }
    return all;
}

} // namespace

bool resolvePointing(std::string& why)
{
    const char* syms[] = { "TTime::ctor", "TTime::dtor", "TTime::valueIn", "gSecondsDomain", "gDesktop", "PRangeSelection::times", "PRangeSelection::hasRow" };
    std::string missing;
    if (!sym::allResolved(syms, std::size(syms), missing)) { why = "missing symbols: " + missing; return false; }
    a.makeTime = sym::fn<TimeFn>("TTime::ctor");
    a.endTime = sym::fn<EndTimeFn>("TTime::dtor");
    a.valueIn = sym::fn<ValueFn>("TTime::valueIn");
    a.times = sym::fn<TimesFn>("PRangeSelection::times");
    a.hasRow = sym::fn<RowFn>("PRangeSelection::hasRow");
    a.seconds = reinterpret_cast<const void*>(sym::get("gSecondsDomain"));
    a.desktop = reinterpret_cast<void**>(sym::get("gDesktop"));
    const std::pair<const char*, int32_t*> offs[] = {
        { "UDesktop.windows", &a.offWindows }, { "CmLinkedList.head", &a.offHead }, { "GEditController.units", &a.offUnits }, { "GEditUnitController.views", &a.offViews },
        { "GViewer.selectionModel", &a.offModel }, { "GSelectionModel.current", &a.offCurrent }, { "PRangeSelection.state", &a.offState }, { "PTrackViewList.rows", &a.offRows },
        { "PTrackList.entries", &a.offEntries }, { "PTrackListEntry.event", &a.offEvent }, { "PMidiViewer.editContext", &a.offContexts }, { "MEditContexts.list", &a.offContextList },
        { "MEditContexts.scope", &a.offScope }, { "MEditContext.track", &a.offTrack }, { "UView.node", &a.offNode },
        { "UINode.children", &a.offChildren }, { "UINode.owner", &a.offOwner }, { "UView.flags", &a.offFlags }, { "UView.flag.attached", &a.flagAttached },
        { "CmContainer.vslot.count", &a.vsCount }, { "CmArray.vslot.at", &a.vsAt }, { "MEditContext.vslot.part", &a.vsPart },
    };
    for (const auto& [name, dst] : offs)
        if (!requireOff(name, *dst, why)) return false;
    return chain_internal::checkSlots({ { ".?AVCmArray@Steinberg@@", 0, a.vsCount, nullptr }, { ".?AVCmArray@Steinberg@@", 0, a.vsAt, nullptr },
                                        { ".?AVMEditContext@Steinberg@@", 0, a.vsPart, nullptr } }, why);
}

std::vector<void*> trackLists()
{
    std::vector<void*> lists;
    void* c = windowController();
    if (!c) return lists;
    for (void* unit : itemsOf(static_cast<char*>(c) + a.offUnits))
        for (void* view : itemsOf(static_cast<char*>(unit) + a.offViews))
            if (cb::isTypeOfCached(view, "PTrackViewList")) lists.push_back(view);
    return lists;
}

std::vector<void*> listRows(void* view)
{
    void* rows = cb::at(view, a.offRows);
    void* entries = rows ? static_cast<char*>(rows) + a.offEntries : nullptr;
    std::vector<void*> all(entries ? static_cast<size_t>(std::max(0, cb::vcall<int32_t>(entries, a.vsCount))) : 0);
    for (int32_t i = 0; i < static_cast<int32_t>(all.size()); ++i) all[static_cast<size_t>(i)] = cb::vcall<void*>(entries, a.vsAt, i);
    return all;
}

bool windowRange(void* project, double& start, double& end, std::vector<void*>& covered)
{
    Tracks tracks;
    bool read = false;
    std::unordered_set<void*> events;
    bool found = false;
    for (void* list : trackLists()) {
        void* range = drawn(list);
        double from = 0, to = 0;
        if (!range || !spanOf(range, from, to)) continue;
        if (!std::exchange(read, true))
            if (const arrange::Ref top = arrange::projectObject(project)) addTracks(arrange::childrenOf(top.p), nullptr, tracks);
        if (!logic::addCovered(rowsOf(list, range, tracks), tracks.places, events)) continue;
        start = found ? std::min(start, from) : from;
        end = found ? std::max(end, to) : to;
        found = true;
    }
    for (void* event : logic::tracksCovered(tracks.places, std::move(events))) covered.push_back(arrange::objectOfEvent(event));
    return found;
}

bool keyEditorRange(void* project, double& start, double& end, std::vector<void*>& parts)
{
    const std::vector<void*> views = keyEditors();
    if (views.empty()) return false;
    const std::unordered_set<void*> ours = partsOf(project);
    std::vector<logic::Editor> editors;
    for (void* view : views) {
        logic::Editor e{ editedBy(view), false };
        std::erase_if(e.parts, [&](void* part) { return !ours.contains(part); });
        double from = 0, to = 0;
        void* range = drawn(view);
        e.range = range && spanOf(range, from, to);
        editors.push_back(std::move(e));
    }
    const int told = logic::editorToTell(editors);
    if (told < 0) return false;
    parts = editors[static_cast<size_t>(told)].parts;
    return editors[static_cast<size_t>(told)].range && spanOf(drawn(views[static_cast<size_t>(told)]), start, end);
}

std::vector<void*> keyEditorParts(void* project, const void* view)
{
    const std::vector<void*> views = keyEditors();
    const auto at = std::find(views.begin(), views.end(), view);
    if (at == views.end()) return {};
    std::vector<void*> parts = editedBy(*at);
    const std::unordered_set<void*> ours = partsOf(project);
    std::erase_if(parts, [&](void* part) { return !ours.contains(part); });
    return parts;
}

} // namespace cucu::service::view
