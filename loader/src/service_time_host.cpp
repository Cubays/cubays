// The calls into Cubase of cubays.exp.time. Cubase's own commands work on a selection or on the locators of a window; what they
// run below that does not. For empty time and for time taken out it is an "action" that visits every track: Cubase makes one on the
// stack, and so does this file. A whole song is copied by IProjectEdit; for single tracks the same is done track by track, as
// IProjectEdit does it inside (0x275C8D0, 0x2760160). Every slot, argument and layout was read in Cubase's code (16.0.10.208).
#include <cstddef>
#include <iterator>
#include "cubase.h"
#include "hooks.h"
#include "service_automation_internal.h"
#include "service_time_internal.h"
#include "symbols.h"

namespace cucu::service::time {

namespace {

struct Slots {
    int32_t visit, act, createWhole, insertWhole, create, insert, setLength;
    int32_t release, project, edit, contextIface, sublist, timeFormat;
    int32_t contextSize, matrixSize, matrixRange, lengthRoot, lengthSeconds;
    int32_t preparer, start, length, checkOnly, allVersions, filter, answer, global, last;
} S;

constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::visit,       "MRoot.vslot.traverse",                ".?AVMRoot@Steinberg@@", 0, "MRoot::visitTracks" },
    { &Slots::act,         "MTimeAction.vslot.act",               ".?AVMInsertTimeAction@Steinberg@@", 0, "MInsertTimeAction::act" },
    { &Slots::act,         "MTimeAction.vslot.act",               ".?AVMDeleteTimeAction@Steinberg@@", 0, "MDeleteTimeAction::act" },
    { &Slots::createWhole, "IProjectEdit.vslot.createTransfer",   ".?AVPProjectEdit@Steinberg@@", 0x10, "PProjectEdit::createTransfer" },
    { &Slots::insertWhole, "IProjectEdit.vslot.insertTransfer",   ".?AVPProjectEdit@Steinberg@@", 0x10, "PProjectEdit::insertTransfer" },
    { &Slots::create,      "MEditMethods.vslot.createTransfer",   ".?AVMMidiTrackEditMethods@Steinberg@@", 0, "MEditMethods::createTransfer" },
    { &Slots::create,      "MEditMethods.vslot.createTransfer",   ".?AVMInstrumentTrackEditMethods@Steinberg@@", 0, "MEditMethods::createTransfer" },
    { &Slots::create,      "MEditMethods.vslot.createTransfer",   ".?AVMSamplerTrackEditMethods@Steinberg@@", 0, "MEditMethods::createTransfer" },
    { &Slots::create,      "MEditMethods.vslot.createTransfer",   ".?AVMAudioEditMethods@Steinberg@@", 0, "MAudioEditMethods::createTransfer" },
    { &Slots::insert,      "MEditMethods.vslot.insertTransfer",   ".?AVMMidiTrackEditMethods@Steinberg@@", 0, "MEditMethods::insertTransfer" },
    { &Slots::insert,      "MEditMethods.vslot.insertTransfer",   ".?AVMInstrumentTrackEditMethods@Steinberg@@", 0, "MEditMethods::insertTransfer" },
    { &Slots::insert,      "MEditMethods.vslot.insertTransfer",   ".?AVMSamplerTrackEditMethods@Steinberg@@", 0, "MEditMethods::insertTransfer" },
    { &Slots::insert,      "MEditMethods.vslot.insertTransfer",   ".?AVMAudioEditMethods@Steinberg@@", 0, "MEditMethods::insertTransfer" },
    { &Slots::setLength,   "MCommand.vslot.doIt",                 ".?AVMProjectLengthCommand@Steinberg@@", 0, "MProjectLengthCommand::doIt" },
};

struct Field { int32_t Slots::*slot; const char* offset; };
constexpr Field kFields[] = {
    { &Slots::release, "FObject.vslot.release" }, { &Slots::project, "MRoot.projectIface" }, { &Slots::edit, "PProjectEdit.iface" },
    { &Slots::sublist, "MEvent.vslot.getSublist" }, { &Slots::timeFormat, "MListNode.vslot.timeFormat" },
    { &Slots::contextIface, "MEditContext.iface" }, { &Slots::contextSize, "MContext.size" },
    { &Slots::matrixSize, "MTransferMatrix.size" }, { &Slots::matrixRange, "MTransferMatrix.range" },
    { &Slots::lengthRoot, "MProjectLengthCommand.root" }, { &Slots::lengthSeconds, "MProjectLengthCommand.length" },
    { &Slots::preparer, "MTimeAction.preparer" }, { &Slots::start, "MTimeAction.start" }, { &Slots::length, "MTimeAction.length" },
    { &Slots::checkOnly, "MTimeAction.checkOnly" }, { &Slots::allVersions, "MTimeAction.allVersions" }, { &Slots::filter, "MTimeAction.filter" },
    { &Slots::answer, "MTimeAction.answer" }, { &Slots::global, "MTimeAction.global" }, { &Slots::last, "MTimeAction.last" },
};

// MInsertTimeAction and MDeleteTimeAction, which differ only in their vtable. resolveHost compares the layout with the map.
struct Action {
    uintptr_t vtable = 0;
    void*     preparer = nullptr;
    double    start = 0, length = 0;
    uint8_t   checkOnly = 0;
    uint8_t   allVersions = 0;
    void*     filter = nullptr;
    uint8_t   answer = 1;                 // stays when no track has a list
    alignas(8) uint8_t global = 0;
    void*     last = nullptr;
};
uintptr_t g_insert = 0, g_remove = 0;     // the two vtables

bool layoutIsTheirs()
{
    const std::pair<int32_t, size_t> fields[] = {
        { S.preparer, offsetof(Action, preparer) }, { S.start, offsetof(Action, start) }, { S.length, offsetof(Action, length) },
        { S.checkOnly, offsetof(Action, checkOnly) }, { S.allVersions, offsetof(Action, allVersions) }, { S.filter, offsetof(Action, filter) },
        { S.answer, offsetof(Action, answer) }, { S.global, offsetof(Action, global) }, { S.last, offsetof(Action, last) },
    };
    for (const auto& [theirs, ours] : fields)
        if (static_cast<size_t>(theirs) != ours) return false;
    return true;
}

// Cubase asks its MEventFilter::accepts about each track and each lane of automation; one that is refused is passed over, the
// ones in it are asked.
struct Filter {
    virtual void* deleting(unsigned) { return this; }
    virtual bool  accepts(void* event) = 0;
};
struct Chosen : Filter {
    bool accepts(void* event) override { return events.count(event) != 0; }
    std::unordered_set<void*> events;
};
struct Linear : Filter {                  // time base
    bool accepts(void* event) override
    {
        void* list = event ? cb::vcall<void*>(event, S.sublist) : nullptr;
        return list && *cb::vcall<int32_t*>(list, S.timeFormat) != 0;
    }
};

// Which copy belongs to which group of events: Cubase's TAssociationArray, as far as the two transfer functions use it, behind the
// matrix they look the groups up in.
struct Pair { void* key; void* value; };
struct Pairs {
    virtual void  slot0() {}
    virtual void  slot1() {}
    virtual int   count() { return static_cast<int>(all.size()); }
    virtual void  slot3() {}
    virtual void  slot4() {}
    virtual bool  add(const Pair* p) { all.push_back(*p); return true; }
    virtual void  slot6() {}
    virtual void  slot7() {}
    virtual void  slot8() {}
    virtual void  slot9() {}
    virtual Pair* at(int index) { return index >= 0 && index < count() ? &all[static_cast<size_t>(index)] : nullptr; }
    std::vector<Pair> all;
};
struct Links { void* matrix = nullptr; Pairs pairs; };

constexpr int32_t kKeepShared = 2;        // what IProjectEdit passes: a shared copy stays one, all else gets content of its own
constexpr uint32_t kLayOver = 0;

std::vector<std::max_align_t> room(int32_t size) { return std::vector<std::max_align_t>(static_cast<size_t>(size) / sizeof(std::max_align_t) + 1); }

void* rootOf(void* project) { return static_cast<char*>(project) - S.project; }
void  releaseObject(void* object) { cb::vcall<void>(object, S.release); }

// MContext of the project itself, in which a stretch is turned into the units of its tracks.
class RootContext {
public:
    explicit RootContext(void* project) : room_(room(S.contextSize))
    {
        sym::fn<void*(__fastcall*)(void*, void*)>("MContext::ofRoot")(get(), rootOf(project));
    }
    ~RootContext() { sym::fn<void(__fastcall*)(void*)>("MContext::dtor")(get()); }
    RootContext(const RootContext&) = delete;
    RootContext& operator=(const RootContext&) = delete;
    void* get() { return room_.data(); }
private:
    std::vector<std::max_align_t> room_;
};

bool addAction(uintptr_t vtable, ProjectEdit& step, void* project, const Scope& scope, double start, double length)
{
    if (!step) return false;
    Chosen chosen;
    for (void* track : scope.tracks) {
        void* event = arrange::eventOfObject(track);
        chosen.events.insert(event);
        for (void* lane : automation::lanesOf(event)) chosen.events.insert(lane);
    }
    arrange::Preparer preparer(step, project);
    Linear linear;
    Action action;
    action.vtable = vtable;
    action.preparer = preparer.get();
    action.start = start;
    action.length = length;
    action.allVersions = scope.wholeSong();
    action.global = scope.wholeSong() && !scope.linearOnly;
    action.filter = scope.linearOnly ? static_cast<Filter*>(&linear) : scope.wholeSong() ? nullptr : &chosen;
    cb::vcall<void>(rootOf(project), S.visit, static_cast<void*>(&action), static_cast<uint8_t>(1), static_cast<uint8_t>(scope.wholeSong()));
    return action.answer != 0;
}

void* mainOf(const Ref& context) { return static_cast<char*>(context.p) - S.contextIface; }
void* methodsOf(const Ref& context) { return sym::fn<void*(__fastcall*)(void*)>("MContext::editMethods")(mainOf(context)); }

} // namespace

bool resolveHost(std::string& why)
{
    std::vector<const char*> symbols{ "Cubase::operatorNew", "PProjectEdit::addCommand", "MContext::ofRoot", "MContext::dtor", "MContext::editMethods", "MTransferMatrix::ctor", "MTransferMatrix::setRange",
                                      "MTransferMatrix::add", "MTransferRange::moveTo", "MProjectLengthCommand::create" };
    for (const SlotNeed<Slots>& n : kNeeds) symbols.push_back(n.fn);
    if (const Verdict v = arrange::canGlue(); !v.ok()) { why = v.text; return false; }        // the Preparer
    std::string missing;
    if (!sym::allResolved(symbols.data(), symbols.size(), missing)) { why = "missing symbols: " + missing; return false; }
    for (const Field& f : kFields)
        if (!requireOff(f.offset, S.*f.slot, why)) return false;
    if (!layoutIsTheirs()) { why = "the time actions of this build have another layout"; return false; }
    const std::vector<uintptr_t> actions = hooks::vtablesOf(std::vector<std::pair<std::string, uint32_t>>{
        { ".?AVMInsertTimeAction@Steinberg@@", 0u }, { ".?AVMDeleteTimeAction@Steinberg@@", 0u } });
    g_insert = actions[0];
    g_remove = actions[1];
    return resolveSlots(S, kNeeds, why);
}

bool addInsert(ProjectEdit& step, void* project, const Scope& scope, double start, double length) { return addAction(g_insert, step, project, scope, start, length); }
bool addRemove(ProjectEdit& step, void* project, const Scope& scope, double start, double length) { return addAction(g_remove, step, project, scope, start, length); }

// ------------------------------------------------------------------ a copy
Stretch::~Stretch() { if (matrix_) releaseObject(matrix_); }

bool Stretch::take(void* project, const Scope& scope, double start, double end)
{
    whole_ = scope.wholeSong();
    if (whole_) {
        ProjectEdit any;                  // the function only reads: the edit stays empty
        return any && cb::vcall<int32_t>(any.iface(), S.createWhole, project, start, end, &matrix_) == 0 && matrix_;
    }
    void* memory = sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(S.matrixSize));
    matrix_ = sym::fn<void*(__fastcall*)(void*)>("MTransferMatrix::ctor")(memory);
    RootContext root(project);
    sym::fn<void(__fastcall*)(void*, double, double, void*)>("MTransferMatrix::setRange")(matrix_, start, end, root.get());
    Links links;
    links.matrix = matrix_;
    for (void* track : scope.tracks) {
        const Ref context = arrange::newContextFor(project, track);
        void* methods = context ? methodsOf(context) : nullptr;
        if (!methods) return false;
        void* content = cb::vcall<void*>(methods, S.create, mainOf(context), start, end - start, kLayOver, kKeepShared, &links);
        if (!content) continue;           // nothing there
        sym::fn<void(__fastcall*)(void*, void*)>("MTransferMatrix::add")(matrix_, content);
        parts_.push_back({ track, content });
    }
    return true;
}

bool Stretch::layOver(ProjectEdit& step, void* project, double at)
{
    if (!step || !matrix_) return false;
    if (whole_) return cb::vcall<int32_t>(step.iface(), S.insertWhole, project, matrix_, at, kLayOver) == 0;
    RootContext root(project);
    void* range = static_cast<char*>(matrix_) + S.matrixRange;
    sym::fn<void(__fastcall*)(void*, double, void*)>("MTransferRange::moveTo")(range, at, root.get());
    arrange::Preparer preparer(step, project);
    Links links;
    links.matrix = matrix_;
    for (const Part& part : parts_) {
        const Ref context = arrange::newContextFor(project, part.track);
        void* methods = context ? methodsOf(context) : nullptr;
        if (!methods || !cb::vcall<uint8_t>(methods, S.insert, preparer.get(), mainOf(context), part.content, range, kLayOver, kKeepShared, &links)) return false;
    }
    return true;
}

// ------------------------------------------------------------------ the length of the project
void addLength(ProjectEdit& step, void* project, double seconds)
{
    void* command = sym::fn<void*(__fastcall*)()>("MProjectLengthCommand::create")();
    *reinterpret_cast<void**>(static_cast<char*>(command) + S.lengthRoot) = rootOf(project);
    *reinterpret_cast<double*>(static_cast<char*>(command) + S.lengthSeconds) = seconds;
    sym::fn<void(__fastcall*)(void*, void*)>("PProjectEdit::addCommand")(static_cast<char*>(step.iface()) - S.edit, command);
}

} // namespace cucu::service::time
