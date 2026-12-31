// Cubase side of the core service "cubays.exp.history" (service_history_internal.h).
//
// MixConsole History: a GFilteredUndoManager of the project over one GUndoManager; its filter says which rows are shown. A row
// is a GDeviceAction whose targets are GDeviceChanges. A value change names its two values by number: they are states in
// Cubase's VST history, and a move that is merged into the row puts another number in for the new one. So the state is the true
// last value, the float beside it stays the first. Values that change together (linked channels, an EQ point) are one row, whose
// title names only one of them.
//
// Edit History: a row is a GAction whose targets are MCommands. Cubase asks a command itself what it works on (slot `collect`);
// there is one such function for each layout of the members, so the function in the slot says where the members are. A command
// points at its event and list as they are, and the rows of Cubase's own window read the same pointers.
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <ctime>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "model.h"
#include "service_abi_logic.h"
#include "service_arrange_internal.h"
#include "service_checks.h"
#include "service_history_internal.h"
#include "service_mixer_internal.h"
#include "service_plugins_internal.h"
#include "symbols.h"
#include "tracks_logic.h"
#include "undo.h"

namespace cucu::service::history {
namespace {

constexpr int kMaxSteps = 4096;      // commands of one row
constexpr int kMaxDepth = 8;         // groups in groups

enum class Layout { None, One, TrackPlace, Move, Size, Several, Group };

struct Slots {
    // both
    int32_t targets, targetCount, targetAt, toCommand, toChange, topAction, refRelease;
    int32_t node, nodeAction, nodeBelow, nodeAbove, second, title, textMemory, textFlags;
    // MixConsole History
    int32_t source, managerIface, filter, accepts;
    int32_t changeType, changeDevice, changeTag, changeText, changeChannel, changeOld, changeNew, changeBefore;
    int32_t stateMgr, statesBegin, statesEnd, stateAt, stateValue, stateNumber, variantType, variantNumber, isNumber;
    int32_t deviceName, valueName, valueByTag, valueTag, paramBase, valueIface, valueNorm, toText, valueFlags, isDifference, law, digits;
    // Edit History
    int32_t collect, doIt, event, list, placeEvent, moveEvent, moveFrom, moveTo, sizeEvent, sizeList, severalEvents, severalList;
    int32_t newName, groupHead, listHead, nodeNext, nodeItem, parentList, eventObject, stringSize;
    int32_t sublist, versionList;
};
Slots S;
uintptr_t g_historyVtable = 0, g_managerVtable = 0;

struct Field { int32_t Slots::*slot; const char* offset; bool mayBeZero = false; };
constexpr Field kFields[] = {
    { &Slots::targets, "GAction.targets" }, { &Slots::targetCount, "TArray.vslot.count" }, { &Slots::targetAt, "TArray.vslot.at" },
    { &Slots::toCommand, "MCommand.actionTarget" }, { &Slots::toChange, "GDeviceChange.actionTarget" },
    { &Slots::refRelease, "IUndoManager.vslot.release" },
    { &Slots::node, "GUndoManager.currentNode" }, { &Slots::nodeAction, "GActionNode.action" }, { &Slots::nodeBelow, "GActionNode.parent" },
    { &Slots::nodeAbove, "GActionNode.activeChild" }, { &Slots::second, "GAction.secondOfDay" }, { &Slots::title, "GAction.title" },
    { &Slots::textMemory, "FString.buffer", true }, { &Slots::textFlags, "FString.flags", true },
    { &Slots::source, "GFilteredUndoManager.source" }, { &Slots::managerIface, "GUndoManager.iundoManager" }, { &Slots::filter, "GFilteredUndoManager.filter" },
    { &Slots::changeType, "GDeviceChange.type" }, { &Slots::changeDevice, "GDeviceChange.instanceId" },
    { &Slots::changeTag, "GDeviceChange.tag" }, { &Slots::changeText, "GDeviceChange.text" },
    { &Slots::changeChannel, "GDeviceChange.channel" }, { &Slots::changeOld, "GDeviceChange.undoStateIdx" },
    { &Slots::changeNew, "GDeviceChange.redoStateIdx" }, { &Slots::changeBefore, "GDeviceChange.beforeValue" },
    { &Slots::stateMgr, "VstHistoryHost.stateMgr" }, { &Slots::statesBegin, "VstHistoryService.vecBegin" },
    { &Slots::statesEnd, "VstHistoryService.vecEnd" }, { &Slots::stateAt, "VstHistoryService.vslot.getState" },
    { &Slots::stateValue, "VstHistoryState.vslot.asValueState" },
    { &Slots::variantType, "VstHistoryVariant.type", true }, { &Slots::variantNumber, "VstHistoryVariant.number" },
    { &Slots::isNumber, "VstHistoryVariant.type.number" },
    { &Slots::deviceName, "PDeviceNode.vslot.getName" }, { &Slots::valueName, "PDeviceNode.vslot.getValueName" },
    { &Slots::valueByTag, "PDeviceNode.vslot.getValueByTag" }, { &Slots::valueTag, "BindingValue.tag" },
    { &Slots::paramBase, "VstParam.tagBase" },
    { &Slots::valueIface, "BindingValue.ivalue" }, { &Slots::valueNorm, "IValue.vslot.getNormalized" },
    { &Slots::valueFlags, "BindingValue.flags" }, { &Slots::isDifference, "BindingValue.flag.difference" },
    { &Slots::law, "VSTVolumeValue.vslot.law" }, { &Slots::digits, "VSTVolumeValue.digits" },
    { &Slots::event, "MCommand.event" }, { &Slots::list, "MCommand.list" },
    { &Slots::placeEvent, "MMoveTrackBeforeOrAfterCommand.event" }, { &Slots::moveEvent, "MMoveCommand.event" },
    { &Slots::moveFrom, "MMoveCommand.from" }, { &Slots::moveTo, "MMoveCommand.to" },
    { &Slots::sizeEvent, "MSizeCommand.event" }, { &Slots::sizeList, "MSizeCommand.list" },
    { &Slots::severalEvents, "MRemoveMultipleCommand.events" }, { &Slots::severalList, "MRemoveMultipleCommand.list" },
    { &Slots::newName, "MRenameCommand.name" }, { &Slots::groupHead, "MMacroCommand.listHead" },
    { &Slots::listHead, "CmLinkedList.head" }, { &Slots::nodeNext, "CmDLinkedList.nodeNext", true },
    { &Slots::nodeItem, "CmDLinkedList.nodeElem" }, { &Slots::parentList, "MEvent.vslot.getParent" },
    { &Slots::eventObject, "MEvent.projectObject" }, { &Slots::stringSize, "FString.size" },
    { &Slots::sublist, "MEvent.vslot.getSublist" }, { &Slots::versionList, "MTrackVariation.list" },
};
constexpr const char* kFiltered = ".?AVGFilteredUndoManager@Steinberg@@";
constexpr const char* kVolume = ".?AVVSTVolumeValue@Steinberg@@";
constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::topAction,   "IUndoManager.vslot.getTopAction",      kFiltered, 0x10, "GFilteredUndoManager::nextUndoAction" },
    { &Slots::accepts,     "GDeviceActionFilter.vslot.accepts",    ".?AVGDeviceActionFilter@MixerHistory@Steinberg@@", 0, "GDeviceActionFilter::accepts" },
    { &Slots::stateNumber, "VstHistoryValueState.vslot.getValue",  ".?AUValueState@History@Vst@Steinberg@@", 0x10, "VstHistoryValueState::getValue" },
    { &Slots::toText,      "BindingValue.vslot.toText",            kVolume, 0, "VSTVolumeValue::toText" },
    { &Slots::collect,     "MCommand.vslot.collect",               ".?AVMRemoveCommand@Steinberg@@", 0, "MCommand::collectOne" },
    { &Slots::collect,     "MCommand.vslot.collect",               ".?AVMRenameCommand@Steinberg@@", 0, "MCommand::collectOne" },
    { &Slots::collect,     "MCommand.vslot.collect",               ".?AVMMoveCommand@Steinberg@@", 0, "MMoveCommand::collect" },
    { &Slots::collect,     "MCommand.vslot.collect",               ".?AVMSizeCommand@Steinberg@@", 0, "MSizeCommand::collect" },
    { &Slots::collect,     "MCommand.vslot.collect",               ".?AVMRemoveMultipleCommand@Steinberg@@", 0, "MRemoveMultipleCommand::collect" },
    { &Slots::collect,     "MCommand.vslot.collect",               ".?AVMMacroCommand@Steinberg@@", 0, "MMacroCommand::collect" },
    { &Slots::doIt,        "MCommand.vslot.doIt",                  ".?AVMRenameCommand@Steinberg@@", 0, "MRenameCommand::doIt" },
};
struct Known { Layout layout; const char* fn; };
constexpr Known kLayouts[] = {
    { Layout::One, "MCommand::collectOne" }, { Layout::One, "MInsertTrackCommand::collect" },
    { Layout::TrackPlace, "MMoveTrackBeforeOrAfterCommand::collect" }, { Layout::Move, "MMoveCommand::collect" },
    { Layout::Size, "MSizeCommand::collect" }, { Layout::Several, "MRemoveMultipleCommand::collect" },
    { Layout::Group, "MMacroCommand::collect" },
};

void* fieldOf(void* object, int32_t offset) { return cb::at<void*>(object, offset); }

// The text Cubase puts into an FString of ours: `f(string)`; "" when that answers false.
template <class F> std::string textFrom(F&& f)
{
    std::vector<uint64_t> room((static_cast<size_t>(S.stringSize) + 7) / 8);
    void* text = room.data();
    sym::fn<void*(__fastcall*)(void*)>("FString::ctor")(text);
    std::string out;
    if (f(text)) out = cb::fstringText(text);
    sym::fn<void(__fastcall*)(void*)>("FString::dtor")(text);
    return out;
}

// ------------------------------------------------------------------ rows
int targetsOf(void* action) { return cb::vcall<int>(static_cast<char*>(action) + S.targets, S.targetCount); }

// Target `i` of a row as the object that has the IActionTarget; its class is `*cls`. nullptr: it is no whole object there.
void* targetObject(void* action, int i, int32_t iface, std::string* cls = nullptr)
{
    void** slot = cb::vcall<void**>(static_cast<char*>(action) + S.targets, S.targetAt, i);
    void* target = slot ? *slot : nullptr;
    if (!target) return nullptr;
    void* object = static_cast<char*>(target) - iface;
    const std::string name = cb::className(object);
    if (name.empty() || name != cb::className(target)) return nullptr;
    if (cls) *cls = name;
    return object;
}

void* changeAt(void* action, int i)
{
    std::string cls;
    void* change = targetObject(action, i, S.toChange, &cls);
    return cls == "GDeviceChange" ? change : nullptr;
}

Row mixRow(void* action, const undo::HistoryRow& h)
{
    Row r;
    const int n = targetsOf(action);
    r.row = hashValue(action, kHashStart);
    r.state = hashValue(n, kHashStart);
    bool named = false;
    for (int i = 0; i < n; ++i) {
        void* change = changeAt(action, i);
        if (!change) continue;
        // The number of the old state is used once in the life of the program and stays: with it the address, which is used
        // again, names one row. What is no value has none; there the title and the time do it.
        const int32_t old = cb::at<int32_t>(change, S.changeOld);
        if (r.parts++ == 0 && cb::at<int32_t>(change, S.changeType) == 1) { r.row = hashValue(old, r.row); named = true; }
        r.state = hashValue(cb::at<int32_t>(change, S.changeNew), r.state);
    }
    if (!named) r.row = hashValue(h.secondOfDay, hashBytes(h.title.data(), h.title.size(), r.row));
    return r;
}

void* targetOf(void* action, int i)
{
    void** slot = cb::vcall<void**>(static_cast<char*>(action) + S.targets, S.targetAt, i);
    return slot ? *slot : nullptr;
}

Row editRow(void* action, const undo::HistoryRow& h)
{
    Row r;
    r.parts = targetsOf(action);
    void* const first = r.parts > 0 ? targetOf(action, 0) : nullptr;
    void* const last = r.parts > 0 ? targetOf(action, r.parts - 1) : nullptr;
    r.row = hashValue(first, hashValue(h.secondOfDay, hashBytes(h.title.data(), h.title.size(), hashValue(action, kHashStart))));
    r.state = hashValue(last, hashValue(r.parts, kHashStart));
    return r;
}

Mark markOf(void* node, void* action, bool done)
{
    Mark m;
    char* const title = static_cast<char*>(action) + S.title;
    m.node = node;
    m.action = action;
    m.title = fieldOf(title, S.textMemory);
    m.titleFlags = cb::at<uint32_t>(title, S.textFlags);
    m.second = cb::at<int32_t>(action, S.second);
    m.parts = targetsOf(action);
    if (m.parts > 0) { m.first = targetOf(action, 0); m.last = targetOf(action, m.parts - 1); }
    m.done = done;
    return m;
}

// Of the rows undo::historyRowsOf gives for the same manager, in the order of the nodes: the undone ones first, then the done ones.
std::vector<Mark> marksOf(void* manager)
{
    std::vector<Mark> out;
    void* const now = fieldOf(static_cast<char*>(manager) - S.managerIface, S.node);
    for (void* node = now ? fieldOf(now, S.nodeAbove) : nullptr; node; node = fieldOf(node, S.nodeAbove))
        if (void* action = fieldOf(node, S.nodeAction)) out.push_back(markOf(node, action, false));
    for (void* node = now; node; node = fieldOf(node, S.nodeBelow))
        if (void* action = fieldOf(node, S.nodeAction)) out.push_back(markOf(node, action, true));
    return out;
}

// ------------------------------------------------------------------ values of the MixConsole History
// The number a state holds. False: it holds none, or there is no such state.
bool stateNumber(int32_t index, double& out)
{
    void* host = index >= 0 ? sym::fn<void*(__fastcall*)()>("VstHistoryHost::instance")() : nullptr;
    void* states = host ? fieldOf(host, S.stateMgr) : nullptr;
    if (!states) return false;
    const uintptr_t begin = cb::at<uintptr_t>(states, S.statesBegin), end = cb::at<uintptr_t>(states, S.statesEnd);
    if (end <= begin || static_cast<size_t>(index) >= (end - begin) / sizeof(void*)) return false;
    void* held = nullptr;                                 // comes with a reference
    cb::vcall<void*>(states, S.stateAt, &held, static_cast<int64_t>(index));
    if (!held) return false;
    bool ok = false;
    if (void* value = cb::vcall<void*>(held, S.stateValue))
        if (void* variant = cb::vcall<void*>(value, S.stateNumber); variant && cb::at<uint16_t>(variant, S.variantType) == S.isNumber) {
            out = cb::at<double>(variant, S.variantNumber);
            ok = true;
        }
    cb::vcall<uint32_t>(held, S.refRelease);
    return ok;
}

// What Cubase shows for `norm` on this value, found without setting it. "": not to be had.
std::string volumeText(void* value, double norm)
{
    if (!cb::isTypeOfCached(value, "VSTVolumeValue") || (cb::at<uint32_t>(value, S.valueFlags) & static_cast<uint32_t>(S.isDifference))) return {};
    if (cb::at<uintptr_t*>(value, 0)[S.toText] != sym::get("VSTVolumeValue::toText")) return {};
    char16_t text[33]{};
    const int32_t law = cb::vcall<int32_t>(value, S.law);
    sym::fn<void(__fastcall*)(double, char16_t*, int32_t, int32_t)>("VSTVolumeValue::textOf")(norm, text, cb::at<int32_t>(value, S.digits), law);
    return narrow(reinterpret_cast<const wchar_t*>(text));
}

bool isValue(void* change) { return cb::at<int32_t>(change, S.changeType) == 1; }

// The texts the history keeps of the values of one row: read once, and only when one is asked for.
class KeptTexts {
public:
    KeptTexts(const std::vector<Listed>& all, void* action) : all_(all)
    {
        for (int i = 0, n = targetsOf(action); i < n; ++i)
            if (void* change = changeAt(action, i); change && isValue(change)) wanted_.insert(keyOf(change));
    }
    const std::vector<Kept>& get()
    {
        if (read_) return kept_;
        read_ = true;
        for (const Listed& r : all_)
            for (int i = 0, n = targetsOf(r.action); i < n; ++i) {
                void* change = changeAt(r.action, i);
                if (!change || !isValue(change) || !wanted_.count(keyOf(change))) continue;
                Kept k{ keyOf(change).first, keyOf(change).second, 0, cb::fstringText(static_cast<char*>(change) + S.changeText) };
                if (!k.text.empty() && stateNumber(cb::at<int32_t>(change, S.changeNew), k.norm)) kept_.push_back(std::move(k));
            }
        return kept_;
    }
private:
    using Key = std::pair<uint64_t, uint32_t>;
    static Key keyOf(void* change) { return { cb::at<uint64_t>(change, S.changeDevice), cb::at<uint32_t>(change, S.changeTag) }; }
    const std::vector<Listed>& all_;
    std::set<Key> wanted_;
    std::vector<Kept> kept_;
    bool read_ = false;
};

void* valueOf(void* device, uint32_t tag)
{
    void* value = device ? cb::vcall<void*>(device, S.valueByTag, static_cast<int32_t>(tag)) : nullptr;
    return value && cb::at<uint32_t>(value, S.valueTag) == tag ? value : nullptr;
}

// The two halves of a title, asked as MixerHistory::GDeviceChange::formatName asks them.
std::string nameOfDevice(void* device)
{
    void* name = device ? cb::vcall<void*>(device, S.deviceName) : nullptr;
    return name ? cb::fstringText(name) : std::string();
}
std::string nameOfValue(void* device, uint32_t tag)
{
    constexpr int32_t kTitleLength = 16;
    if (!valueOf(device, tag)) return {};
    return textFrom([&](void* text) { return cb::vcall<uint8_t>(device, S.valueName, static_cast<int32_t>(tag), text, kTitleLength) != 0; });
}

std::string textFor(void* device, const Change& c, double norm, KeptTexts& kept)
{
    void* value = valueOf(device, c.tag);
    if (value)
        if (std::string text = volumeText(value, norm); !text.empty()) return text;
    if (std::string text = keptText(kept.get(), c.device, c.tag, norm); !text.empty()) return text;
    if (!value) return {};
    if (sameNorm(cb::vcall<float>(static_cast<char*>(value) + S.valueIface, S.valueNorm), static_cast<float>(norm))) return cb::valueToString(value);
    if (c.flags & CU_HIST_MIX_PARAMETER) {
        char text[256]{};
        if (plugins_internal::params::paramToText(c.device, c.tag - static_cast<uint32_t>(S.paramBase), norm, text, sizeof text) > 0) return text;
    }
    return {};
}

// `values`: how many the row has. With none its title is about the whole row.
Change changeOf(void* change, const std::string& title, int values, bool alone, KeptTexts& kept)
{
    Change c;
    c.device = cb::at<uint64_t>(change, S.changeDevice);
    void* device = c.device ? plugins_internal::resolveDeviceById(c.device) : nullptr;
    void* channel = fieldOf(change, S.changeChannel);     // a weak pointer: null when the channel is gone
    if (!channel && device) channel = cb::isTypeOfCached(device, "VstCtrlEffect") ? plugins_internal::channelOfDevice(device) : device;
    if (const mixer_internal::Channel ch = mixer_internal::channelOfDevice(channel); ch.dev) {
        c.track = ch.track;
        c.channel = mixer_internal::nameOf(ch);
        cb::deviceInstanceId(ch.dev, &c.channelId);
        if (!device && c.channelId == c.device) device = ch.dev;    // a MIDI channel that came back with an Undo is not found by its id
    }
    if (!isValue(change)) {
        if (!values) c.value = title;
        return c;
    }
    c.kind = CU_HIST_MIX_VALUE;
    c.tag = cb::at<uint32_t>(change, S.changeTag);
    if (!device) c.flags |= CU_HIST_MIX_DEVICE_GONE;
    if (c.tag >= static_cast<uint32_t>(S.paramBase)) c.flags |= CU_HIST_MIX_PARAMETER;
    nameChange(title, alone, nameOfDevice(device), alone ? std::string() : nameOfValue(device, c.tag), c.deviceName, c.value);
    if (!stateNumber(cb::at<int32_t>(change, S.changeOld), c.oldNorm)) c.oldNorm = cb::at<float>(change, S.changeBefore);
    c.flags |= CU_HIST_MIX_HAS_OLD;
    if (stateNumber(cb::at<int32_t>(change, S.changeNew), c.newNorm)) c.flags |= CU_HIST_MIX_HAS_NEW;
    c.newText = cb::fstringText(static_cast<char*>(change) + S.changeText);
    if (c.newText.empty() && (c.flags & CU_HIST_MIX_HAS_NEW)) c.newText = textFor(device, c, c.newNorm, kept);
    c.oldText = textFor(device, c, c.oldNorm, kept);
    return c;
}

// ------------------------------------------------------------------ steps of the Edit History
// Which members the command has: the function in its slot `collect`, looked up once for each vtable.
Layout layoutOf(void* command)
{
    static std::map<uintptr_t, Layout> known;
    const uintptr_t vt = cb::at<uintptr_t>(command, 0);
    if (auto it = known.find(vt); it != known.end()) return it->second;
    Layout layout = Layout::None;
    if (hooks::vtableSlots(vt) > static_cast<size_t>(S.collect)) {
        const uintptr_t fn = reinterpret_cast<const uintptr_t*>(vt)[S.collect];
        for (const Known& k : kLayouts)
            if (fn == sym::get(k.fn)) layout = k.layout;
    }
    known.emplace(vt, layout);
    return layout;
}

// One command that changes one thing. `from`, `to`: the lists it was and is in when the command is done; `to` alone for one
// that stays where it is.
struct Leaf { void* command; std::string cls; void* event; void* from; void* to; };

// `f(leaf)` for every command in `command`. False: more than kMaxSteps, the rest is left out.
template <class F> bool eachLeaf(void* command, const std::string& cls, int depth, int& budget, F&& f)
{
    auto leaf = [&](void* event, void* from, void* to) {
        if (--budget < 0) return false;
        if (event && cb::isTypeOfCached(event, "MEvent")) f(Leaf{ command, cls, event, from, to });
        return true;
    };
    switch (layoutOf(command)) {
    case Layout::One: return leaf(fieldOf(command, S.event), nullptr, fieldOf(command, S.list));
    case Layout::TrackPlace: return leaf(fieldOf(command, S.placeEvent), nullptr, nullptr);
    case Layout::Move: return leaf(fieldOf(command, S.moveEvent), fieldOf(command, S.moveFrom), fieldOf(command, S.moveTo));
    case Layout::Size: return leaf(fieldOf(command, S.sizeEvent), nullptr, fieldOf(command, S.sizeList));
    case Layout::Several: {
        void* list = fieldOf(command, S.severalList);
        for (void* node = fieldOf(command, S.severalEvents + S.listHead); node; node = fieldOf(node, S.nodeNext))
            if (!leaf(fieldOf(node, S.nodeItem), nullptr, list)) return false;
        return true;
    }
    case Layout::Group:
        if (depth >= kMaxDepth) return false;
        for (void* node = fieldOf(command, S.groupHead); node; node = fieldOf(node, S.nodeNext)) {
            if (--budget < 0) return false;
            void* inner = fieldOf(node, S.nodeItem);
            const std::string name = cb::className(inner);
            if (!name.empty() && !eachLeaf(inner, name, depth + 1, budget, f)) return false;
        }
        return true;
    case Layout::None: break;
    }
    return true;
}
template <class F> bool eachLeafOf(void* action, F&& f)
{
    int budget = kMaxSteps;
    bool all = true;
    for (int i = 0, n = targetsOf(action); all && i < n; ++i) {
        std::string cls;
        if (void* command = targetObject(action, i, S.toCommand, &cls)) all = eachLeaf(command, cls, 0, budget, f);
    }
    return all;
}

bool isTrack(void* event) { return cb::isTypeOfCached(event, "MTrackEvent") && !tracks::isLane(cb::className(event)); }

std::string nameOfEvent(void* event) { return arrange::nameOf(arrange::objectOfEvent(event)); }

int objectOf(void* event)
{
    if (cb::isTypeOfCached(event, "MTrackEvent")) return isTrack(event) ? CU_HIST_OBJ_TRACK : CU_HIST_OBJ_LANE;
    if (cb::isTypeOfCached(event, "MPartEvent")) return CU_HIST_OBJ_PART;
    if (cb::isTypeOfCached(event, "MMidiNote")) return CU_HIST_OBJ_NOTE;
    if (cb::isTypeOfCached(event, "MAudioEvent")) return CU_HIST_OBJ_EVENT;
    if (cb::isTypeOfCached(event, "MParamEvent")) return CU_HIST_OBJ_POINT;
    return arrange::isController(arrange::objectOfEvent(event)) ? CU_HIST_OBJ_CONTROLLER : CU_HIST_OBJ_OTHER;
}

// What is in the project now (isThere and placeOf of the logic ask it). The parts of a track are all in its list; a lane shows some
// of them and can count as an owner of the list too. A track has one list for each of its versions, and only that of the active
// one names the track as its owner.
class Present {
public:
    Present()
    {
        void* project = arrange::activeProject();
        if (!project) return;
        for (void* t : arrange::allTracks(project)) {
            void* event = arrange::eventOfObject(t);
            tracks_.emplace(event, t);
            if (void* list = cb::vcall<void*>(event, S.sublist)) lists_.emplace(list, event);
            for (int32_t i = 0, n = arrange::hasVersions(t) ? arrange::versionCount(t) : 0; i < n; ++i)
                if (void* version = sym::fn<void*(__fastcall*)(void*, int32_t)>("MTrackEvent::versionAt")(event, i))
                    if (void* list = fieldOf(version, S.versionList)) lists_.emplace(list, event);
        }
    }
    CuTrack handleOf(void* track) const
    {
        const auto it = tracks_.find(track);
        return it == tracks_.end() ? nullptr : arrange::handleOf(it->second);
    }
    bool  isTrack(void* event) const { return history::isTrack(event); }
    bool  isPart(void* event) const { return cb::isTypeOfCached(event, "MPartEvent"); }
    bool  has(void* track) const { return tracks_.count(track) != 0; }
    void* listOf(void* event) const { return cb::vcall<void*>(event, S.parentList); }   // Cubase clears it when it takes the event out
    void* ownerOf(void* list) const
    {
        if (const auto it = lists_.find(list); it != lists_.end()) return it->second;
        void* event = sym::fn<void*(__fastcall*)(void*, int32_t)>("MTrackList::at")(list, 0);   // of shared copies the first
        return event && cb::isTypeOfCached(event, "MEvent") ? event : nullptr;
    }
private:
    std::map<void*, void*> tracks_;                       // event -> object
    std::map<void*, void*> lists_;                        // of a track, for each version -> the track's event
};

// Every rename in the history, by the event it is about, the oldest first: read once, and only when there is one to name. What a
// command holds changes with Undo and Redo, so this is as good as the marks of the rows are.
class Renames {
public:
    explicit Renames(const std::vector<Listed>& all) : all_(all) {}
    void namesOf(void* event, void* command, const std::string& now, std::string& before, std::string& after)
    {
        read();
        const Held& h = held_[event];
        const size_t index = static_cast<size_t>(std::find(h.commands.begin(), h.commands.end(), command) - h.commands.begin());
        renameNames(h.renames, now, index, before, after);
    }
private:
    struct Held { std::vector<Rename> renames; std::vector<void*> commands; };
    void read()
    {
        if (read_) return;
        std::map<void*, Held> held;
        for (auto r = all_.rbegin(); r != all_.rend(); ++r)
            eachLeafOf(r->action, [&](const Leaf& l) {
                if (l.cls != "MRenameCommand") return;
                Held& h = held[l.event];
                h.renames.push_back({ cb::fstringText(static_cast<char*>(l.command) + S.newName), r->row.done });
                h.commands.push_back(l.command);
            });
        held_ = std::move(held);
        read_ = true;                                     // not before: a fault in between leaves nothing half read
    }
    const std::vector<Listed>& all_;
    std::map<void*, Held> held_;
    bool read_ = false;
};

// The Edit History as it was read last.
KeptRows<Listed> g_edits;
std::optional<Renames> g_renames;        // of g_edits

std::vector<Listed> editRows(std::vector<undo::HistoryRow> all)
{
    std::vector<Listed> out;
    for (undo::HistoryRow& h : all) {
        void* action = const_cast<void*>(h.action);
        Listed l{ action, editRow(action, h) };
        l.row.done = h.done;
        l.row.secondOfDay = h.secondOfDay;
        l.row.title = std::move(h.title);
        out.push_back(std::move(l));
    }
    return out;
}

std::vector<Listed> readEdits(void* manager)
{
    std::vector<Listed> out = editRows(undo::historyRowsOf(manager));
    g_renames.reset();
    return out;
}

} // namespace

bool resolveHost(std::string& why)
{
    std::vector<const char*> symbols{ "MixerHistory::undoManagerOf", "GAction::getDescription", "VstHistoryHost::instance", "MTrackList::at",
                                      "MTrackEvent::versionAt", "VSTVolumeValue::textOf", "FString::ctor", "FString::dtor", "GUndoManager::vftableIUndoManager" };
    for (const SlotNeed<Slots>& n : kNeeds) symbols.push_back(n.fn);
    for (const Known& k : kLayouts) symbols.push_back(k.fn);
    if (!sym::allResolved(symbols.data(), symbols.size(), why)) { why = "missing symbols: " + why; return false; }
    for (const Field& f : kFields)
        if (!requireOff(f.offset, S.*f.slot, why, f.mayBeZero)) return false;
    if (!resolveSlots(S, kNeeds, why)) return false;

    const std::vector<uintptr_t> vts = hooks::vtablesOf(std::vector<std::pair<std::string, uint32_t>>{
        { kFiltered, 0x10 }, { ".?AVVstHistoryServiceDefault@History@Vst@Steinberg@@", 0x10 }, { kVolume, 0 },
        { ".?AVMMidiPartEvent@Steinberg@@", 0 }, { ".?AVVSTChannel@Steinberg@@", 0 }, { kVolume, static_cast<uint32_t>(S.valueIface) },
        { ".?AVVstCtrlEffect@Steinberg@@", 0 }, { ".?AVMTrackEvent@Steinberg@@", 0 } });
    g_historyVtable = vts[0];
    g_managerVtable = sym::get("GUndoManager::vftableIUndoManager");
    return checkVtable(vts[1], S.stateAt, "VstHistoryServiceDefault", why) && checkVtable(vts[2], S.law, "VSTVolumeValue", why) &&
           checkVtable(vts[3], S.parentList, "MMidiPartEvent", why) && checkVtable(vts[4], S.valueByTag, "VSTChannel", why) &&
           checkVtable(vts[5], S.valueNorm, "VSTVolumeValue's IValue", why) &&
           checkVtable(vts[4], S.valueName, "VSTChannel", why) && checkVtable(vts[6], S.valueName, "VstCtrlEffect", why) &&
           checkVtable(vts[4], S.deviceName, "VSTChannel", why) && checkVtable(vts[6], S.deviceName, "VstCtrlEffect", why) &&
           checkVtable(vts[7], S.sublist, "MTrackEvent", why);
}

uint64_t projectOf()
{
    void* root = cb::activeRoot();
    return root ? hashValue(root, kHashStart) : 0;
}

int32_t secondOfDayNow()
{
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    return localtime_s(&local, &now) == 0 ? local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec : 0;
}

Found listRows(int which, std::vector<Listed>& out)
{
    out.clear();
    void* root = cb::activeRoot();
    if (!root) return Found::NoProject;
    void* filter = nullptr;
    void* manager = nullptr;
    if (which == CU_HIST_MIXER) {
        void* history = sym::fn<void*(__fastcall*)(void*)>("MixerHistory::undoManagerOf")(root);   // makes it, empty, when Cubase had no use for it yet
        manager = managerBehind(history, { S.source, S.managerIface, g_historyVtable, g_managerVtable });
        filter = manager ? fieldOf(history, S.filter) : nullptr;
        if (!filter) return Found::Unknown;
    } else {
        manager = undo::activeManager();
        if (!manager) return Found::Unknown;
        out = readEdits(manager);
        g_edits.put(marksOf(manager), out);                 // so the rows a client knows are the ones that are kept
        return Found::Rows;
    }
    for (undo::HistoryRow& h : undo::historyRowsOf(manager)) {
        void* action = const_cast<void*>(h.action);
        // A row whose channels are all gone stays in the list, but Cubase shows it no more and Undo passes it by.
        if (!cb::vcall<uint8_t>(filter, S.accepts, action)) continue;
        Listed l{ action, mixRow(action, h) };
        l.row.done = h.done;
        l.row.secondOfDay = h.secondOfDay;
        l.row.title = std::move(h.title);
        out.push_back(std::move(l));
    }
    return Found::Rows;
}

Found listEnds(int which, std::vector<Listed>& out)
{
    if (which != CU_HIST_EDIT) return listRows(which, out);
    out.clear();
    if (!cb::activeRoot()) return Found::NoProject;
    void* manager = undo::activeManager();
    if (!manager) return Found::Unknown;
    out = editRows(undo::historyEndsOf(manager));
    return Found::Rows;
}

Found findEditRow(uint64_t id, const Listed*& row)
{
    row = nullptr;
    if (!cb::activeRoot()) return Found::NoProject;
    void* manager = undo::activeManager();
    if (!manager) return Found::Unknown;
    row = g_edits.find(marksOf(manager), id, [&] { return readEdits(manager); },
                       [](const Listed& l) { return cb::fstringText(static_cast<char*>(l.action) + S.title) == l.row.title; });
    return Found::Rows;
}

std::string descriptionOf(void* action)
{
    return textFrom([&](void* text) { return sym::fn<uint8_t(__fastcall*)(void*, void*)>("GAction::getDescription")(action, text) != 0; });
}

std::vector<Change> mixChangesOf(const std::vector<Listed>& all, const Listed& row)
{
    KeptTexts kept(all, row.action);
    std::vector<void*> changes;
    int values = 0;
    for (int i = 0, n = targetsOf(row.action); i < n; ++i)
        if (void* change = changeAt(row.action, i)) { changes.push_back(change); values += isValue(change); }
    std::vector<Change> out;
    for (void* change : changes) out.push_back(changeOf(change, row.row.title, values, changes.size() == 1, kept));
    return out;
}

std::vector<Item> editItemsOf(const Listed& row, bool& truncated)
{
    std::vector<Step> steps;
    const Present present;
    if (!g_renames) g_renames.emplace(g_edits.rows());
    truncated = !eachLeafOf(row.action, [&](const Leaf& l) {
        Step s;
        s.what = reinterpret_cast<uintptr_t>(l.event);
        s.kind = editKindOf(l.cls);
        s.object = objectOf(l.event);
        const bool ofItsOwn = namedAlone(s.object) && s.object != CU_HIST_OBJ_OTHER;
        if (ofItsOwn) s.name = nameOfEvent(l.event);
        if (s.object == CU_HIST_OBJ_TRACK) {
            s.track = present.handleOf(l.event);
            if (!s.track) s.flags |= CU_HIST_ITEM_GONE;
        } else {
            const Place at = placeOf(present, l.to);
            if (at.track) {
                s.track = present.handleOf(at.track);
                s.trackName = nameOfEvent(at.track);
            }
            if (at.part) s.part = nameOfEvent(at.part);
            if (l.from)
                if (const Place from = placeOf(present, l.from); from.track && from.track != at.track) s.fromTrack = nameOfEvent(from.track);
            if ((s.object == CU_HIST_OBJ_PART || s.object == CU_HIST_OBJ_EVENT) && !isThere(present, l.event)) s.flags |= CU_HIST_ITEM_GONE;
        }
        if (l.cls == "MRenameCommand") g_renames->namesOf(l.event, l.command, s.name, s.oldName, s.name);
        steps.push_back(std::move(s));
    });
    return foldSteps(steps);
}

} // namespace cucu::service::history
