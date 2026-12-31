// cubays.exp.audio: Direct Offline Processing without its window. As the window does it: the range of an event as an item, the processes
// with their settings, one command per event made of both, and all commands as a job for Cubase's own queue. That runs them on a
// thread of its own and adds the row when they have ended. The window's question about a clip several events show belongs to the
// window; what its "New Version" does is ownClip.
#include <windows.h>
#include <cstring>
#include "cubase.h"
#include "log.h"
#include "service_abi_logic.h"
#include "service_audio_offline.h"
#include "service_checks.h"
#include "symbols.h"

namespace cucu::service::audio::offline {

namespace {

struct Slots {
    int32_t queueAdd, show, count, isActive, at, name, start, length, setRange, canRun, algorithms, algorithmName, algorithmAt, isSame, channels, undo;
    int32_t queue, job, waiting, worker, state, itemSize, itemsSize, itemsReference, viewSize, viewReference, list;
    int32_t slotSize, slotText, slotId, slotData, slotProcess, streamSize, textSize, rowSize, replaceSize, flags, processes;
    int32_t gain, loudness, peak, lufs, mode, holder, curve, rate, factor, stretchAlgorithm, semitones, cents, pitchAlgorithm;
} S;

constexpr const char* kList = ".?AVHistory@0AudioProcess@Steinberg@@";
constexpr const char* kCommand = ".?AVPAudioProcessCommand@AudioProcess@Steinberg@@";
constexpr const char* kProcess = ".?AVPAudioProcess@AudioProcess@Steinberg@@";
constexpr const char* kPresets = ".?AVFPresetList@Steinberg@@";
constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::queueAdd,      "ICommandQueue.vslot.add",           ".?AVCommandQueue@AudioProcess@Steinberg@@", 0x28, "CommandQueue::add" },
    { &Slots::show,          "ProcessHistoryView.vslot.show",     ".?AVSingleHistory@History@AudioProcess@Steinberg@@", 0, "ProcessHistoryView::show" },
    { &Slots::count,         "IProcessHistory.vslot.count",       kList,    0x18, "ProcessHistory::count" },
    { &Slots::isActive,      "IProcessHistory.vslot.isActive",    kList,    0x18, "ProcessHistory::isActive" },
    { &Slots::at,            "IProcessHistory.vslot.at",          kList,    0x18, "ProcessHistory::at" },
    { &Slots::name,          "PAudioProcessCommand.vslot.name",   kCommand, 0, "PAudioProcessCommand::name" },
    { &Slots::start,         "PAudioProcessCommand.vslot.start",  kCommand, 0, "PAudioProcessCommand::start" },
    { &Slots::length,        "PAudioProcessCommand.vslot.length", kCommand, 0, "PAudioProcessCommand::length" },
    { &Slots::setRange,      "PAudioProcess.vslot.setRange",      kProcess, 0, "PAudioProcess::setRange" },
    { &Slots::canRun,        "PAudioProcess.vslot.canRun",        kProcess, 0, "PAudioProcess::canRun" },
    { &Slots::algorithms,    "FPresetList.vslot.count",           kPresets, 0, "FPresetList::count" },
    { &Slots::algorithmName, "FPresetList.vslot.name",            kPresets, 0, "FPresetList::name" },
    { &Slots::algorithmAt,   "FPresetList.vslot.at",              kPresets, 0, "FPresetList::at" },
    { &Slots::channels,      "PAudioClip.vslot.getChannels",      ".?AVPAudioClip@Steinberg@@", 0, "PAudioClip::channels" },
};
struct Field { int32_t Slots::*slot; const char* offset; };
constexpr Field kFields[] = {
    { &Slots::undo, "MCommand.vslot.undo" }, { &Slots::isSame, "IStretchAlgorithm.vslot.isSame" }, { &Slots::queue, "CommandQueue.iface" }, { &Slots::job, "CommandQueue.job" }, { &Slots::waiting, "CommandQueue.waiting" },
    { &Slots::worker, "CommandQueue.worker" }, { &Slots::state, "CommandWorker.state" }, { &Slots::itemSize, "ProcessItem.size" }, { &Slots::itemsSize, "ProcessItems.size" },
    { &Slots::itemsReference, "ProcessItems.reference" }, { &Slots::viewSize, "ProcessHistoryView.size" }, { &Slots::viewReference, "ProcessHistoryView.reference" },
    { &Slots::list, "ProcessHistory.iface" }, { &Slots::slotSize, "ProcessSlot.size" }, { &Slots::slotText, "ProcessSlot.text" }, { &Slots::slotId, "ProcessSlot.id" },
    { &Slots::slotData, "ProcessSlot.data" }, { &Slots::slotProcess, "ProcessSlot.process" }, { &Slots::streamSize, "FMemoryStream.objectSize" }, { &Slots::textSize, "FString.size" },
    { &Slots::rowSize, "MMacroCommand.size" }, { &Slots::replaceSize, "MAudioClipReplaceCommand.size" }, { &Slots::flags, "MCommand.flags" }, { &Slots::processes, "PAudioClip.processes" },
    { &Slots::gain, "PGain.factor" }, { &Slots::loudness, "PNormalize.loudness" }, { &Slots::peak, "PNormalize.peak" }, { &Slots::lufs, "PNormalize.lufs" },
    { &Slots::mode, "PChannelProcess.mode" }, { &Slots::holder, "PFadeProcess.holder" }, { &Slots::curve, "PFadeProcess.curve" }, { &Slots::rate, "PResample.rate" },
    { &Slots::factor, "PTimeStretchProcess.factor" }, { &Slots::stretchAlgorithm, "PTimeStretchProcess.algorithm" }, { &Slots::semitones, "PTimebanditPitchProcess.semitones" },
    { &Slots::cents, "PTimebanditPitchProcess.cents" }, { &Slots::pitchAlgorithm, "PTimebanditPitchProcess.algorithm" },
};

// An FString of ours.
class Text {
public:
    Text(const wchar_t* text = L"")
    {
        sym::fn<void*(__fastcall*)(void*)>("FString::ctor")(room_);
        if (*text) sym::fn<void*(__fastcall*)(void*, const wchar_t*, int32_t, uint8_t)>("FString::assign")(room_, text, -1, 1);
    }
    ~Text() { sym::fn<void(__fastcall*)(void*)>("FString::dtor")(room_); }
    Text(const Text&) = delete;
    Text& operator=(const Text&) = delete;
    void* get() { return room_; }
private:
    void* room_[3]{};
};

struct Item {                             // AudioProcess::Selection::Item
    void*   vtable;
    void*   event;
    void*   clip;
    int64_t id, start, length, tail;
    int32_t kind;
    uint8_t readOnly;
};
struct Vector { void* begin; void* end; void* capacity; };
struct PtrList { void** data; size_t bytes; void* rest; };          // IPtrList
struct Shown { void* processes; uint64_t on; };
struct Parameters {                       // of the two functions that make the commands
    Vector   indexes{};                   // uint32_t: which processes go
    void*    items = nullptr;
    void*    view = nullptr;
    Vector   slots{};                     // the processes that come
    PtrList  commands{};
    uint8_t  bypass = 0;
    int32_t  tail[2]{};                   // none
    Text     text;
    void*    rest = nullptr;
};

bool okay(int32_t slotSize, std::string& why, const char* name, size_t is)
{
    if (static_cast<size_t>(slotSize) == is) return true;
    why = name;
    return false;
}

void* zeroed(int32_t size)
{
    void* const room = sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(size));
    return std::memset(room, 0, static_cast<size_t>(size));
}
char* queue() { return static_cast<char*>(sym::fn<void*(__fastcall*)()>("CommandQueue::instance")()); }
void* processesOf(void* clip) { return cb::at(clip, S.processes); }
template <class T> void put(void* object, int32_t offset, T value) { *reinterpret_cast<T*>(static_cast<char*>(object) + offset) = value; }

struct Range { int64_t start = 0, length = 0, tail = -1; };
bool rangeOf(void* event, Range& r) { return sym::fn<uint8_t(__fastcall*)(void*, int64_t*, int64_t*, int64_t*)>("AudioProcess::rangeOf")(event, &r.start, &r.length, &r.tail) != 0; }

// One item, in a collection of Cubase's; the reference is the one it counts in a base class.
struct Held { void* object = nullptr; Ref reference; };
Held itemsOf(void* event)
{
    static int64_t next = 0;
    Range r;
    Held h;
    if (!rangeOf(event, r)) return h;
    const bool editable = sym::fn<uint8_t(__fastcall*)(void*)>("AudioProcess::isEditable")(event) != 0;
    Item item;
    sym::fn<void*(__fastcall*)(void*, void*, int64_t, int64_t, int64_t, int32_t, int64_t*, uint8_t)>("ProcessItem::ctor")(&item, event, r.start, r.length, r.tail, 0, &next, editable ? 0 : 1);
    const Ref used(item.event);
    const Vector one{ &item, &item + 1, &item + 1 };
    h.object = sym::fn<void*(__fastcall*)(void*, const Vector*, int32_t)>("ProcessItems::ctor")(zeroed(S.itemsSize), &one, 1);
    h.reference = Ref(static_cast<char*>(h.object) + S.itemsReference);
    return h;
}
Held viewOf(void* clip)
{
    Held h;
    h.object = sym::fn<void*(__fastcall*)(void*, void*, int32_t)>("ProcessHistoryView::ctor")(zeroed(S.viewSize), queue() + S.queue, 1);
    h.reference = Ref(static_cast<char*>(h.object) + S.viewReference);
    Shown shown{ processesOf(clip), 1 };
    const Vector one{ &shown, &shown + 1, &shown + 1 };
    cb::vcall<uint8_t>(h.object, S.show, &one);
    return h;
}

// The processes of a job, as Cubase takes them.
class ProcessSlots {
public:
    explicit ProcessSlots(const std::vector<Ref>* processes)       // null: none
        : count_(processes ? processes->size() : 0)
    {
        room_.resize(count_ * static_cast<size_t>(S.slotSize) / sizeof(void*));
        for (size_t i = 0; i < count_; ++i) {
            char* const slot = at(i);
            sym::fn<void*(__fastcall*)(void*)>("FString::ctor")(slot);
            sym::fn<void*(__fastcall*)(void*)>("FString::ctor")(slot + S.slotText);
            sym::fn<void*(__fastcall*)(void*)>("FUID::ctor")(slot + S.slotId);
            for (int k = 0; k < 2; ++k) sym::fn<void*(__fastcall*)(void*, int32_t)>("FMemoryStream::ctor")(slot + S.slotData + k * S.streamSize, 1);
            cb::vcall<uint32_t>((*processes)[i].p, sym::off("FObject.vslot.addRef", 1));       // the slot releases it
            put(slot, S.slotProcess, (*processes)[i].p);
        }
    }
    ~ProcessSlots() { for (size_t i = 0; i < count_; ++i) sym::fn<void(__fastcall*)(void*)>("ProcessSlot::dtor")(at(i)); }
    ProcessSlots(const ProcessSlots&) = delete;
    ProcessSlots& operator=(const ProcessSlots&) = delete;
    Vector get() { return { at(0), at(count_), at(count_) }; }
private:
    char* at(size_t i) { return reinterpret_cast<char*>(room_.data()) + i * static_cast<size_t>(S.slotSize); }
    std::vector<void*> room_;
    size_t count_;
};

// ------------------------------------------------------------------ algorithms
void* algorithmList() { return reinterpret_cast<void*>(sym::get("gStretchAlgorithms")); }
int   algorithmCount() { return cb::vcall<int32_t>(algorithmList(), S.algorithms, static_cast<uint8_t>(0)); }
std::string algorithmName(int i)
{
    const auto* name = cb::vcall<const wchar_t*>(algorithmList(), S.algorithmName, i);
    return name ? narrow(name) : std::string();
}
Ref algorithmAt(int i) { return arrange::query(cb::vcall<void*>(algorithmList(), S.algorithmAt, i), *reinterpret_cast<const GUID*>(sym::get("StretchAlgorithm.iid"))); }
std::string nameOfAlgorithm(void* algorithm)
{
    for (int i = 0, n = algorithm ? algorithmCount() : 0; i < n; ++i)
        if (const Ref one = algorithmAt(i); one && cb::vcall<uint8_t>(one.p, S.isSame, algorithm)) return algorithmName(i);      // it is a copy
    return {};
}
bool setAlgorithm(void* process, int32_t offset, const std::string& name, int byDefault)
{
    int wanted = name.empty() ? byDefault : -1;
    for (int i = 0, n = algorithmCount(); wanted < 0 && i < n; ++i)
        if (algorithmName(i) == name) wanted = i;
    Ref algorithm = wanted < 0 ? Ref() : algorithmAt(wanted);
    if (!algorithm) return false;
    const Ref before(cb::at(process, offset));
    put(process, offset, std::exchange(algorithm.p, nullptr));
    return true;
}
constexpr int kTimeAlgorithm = 0, kPitchAlgorithm = 1;       // "elastique Pro" - Time and - Pitch are the first ones in the list

// ------------------------------------------------------------------ settings
bool write(void* process, const CuAudioProcess& p)
{
    switch (p.kind) {
    case CU_AUDIO_PROCESS_GAIN: put(process, S.gain, logic::gainOfDb(p.value)); break;
    case CU_AUDIO_PROCESS_NORMALIZE:
        put(process, S.loudness, static_cast<int16_t>(p.mode));
        if (p.mode == CU_AUDIO_NORMALIZE_PEAK) put(process, S.peak, logic::gainOfDb(p.value));
        else put(process, S.lufs, static_cast<float>(p.value));
        break;
    case CU_AUDIO_PROCESS_PHASE: case CU_AUDIO_PROCESS_FLIP: put(process, S.mode, p.mode); break;
    case CU_AUDIO_PROCESS_RESAMPLE: put(process, S.rate, static_cast<float>(p.value)); break;
    case CU_AUDIO_PROCESS_STRETCH: put(process, S.factor, p.value); return setAlgorithm(process, S.stretchAlgorithm, p.algorithmUtf8, kTimeAlgorithm);
    case CU_AUDIO_PROCESS_PITCH: {
        const logic::Transpose t = logic::transposeOf(p.value);
        put(process, S.semitones, t.semitones);
        put(process, S.cents, t.cents);
        return setAlgorithm(process, S.pitchAlgorithm, p.algorithmUtf8, kPitchAlgorithm);
    }
    default:
        if (logic::hasShape(p.kind)) {
            const Ref shape = newShape(p.mode, p.points, p.pointCount);
            sym::fn<void(__fastcall*)(void*, void*)>("InterpolatorHolder::set")(static_cast<char*>(process) + S.holder, shape.p);
        }
    }
    return true;
}

void read(void* process, CuAudioProcess& p)
{
    const std::string cls = cb::className(process);
    if (cls == "PAFxProcess") p.flags |= CU_AUDIO_PROCESS_PLUGIN;
    for (const logic::ProcessKind& k : logic::kProcessKinds)
        if (cls == k.cls) p.kind = k.kind;
    std::string algorithm;
    switch (p.kind) {
    case CU_AUDIO_PROCESS_GAIN: p.value = logic::dbOfGain(cb::at<double>(process, S.gain)); break;
    case CU_AUDIO_PROCESS_NORMALIZE:
        p.mode = cb::at<int16_t>(process, S.loudness);
        p.value = p.mode == CU_AUDIO_NORMALIZE_PEAK ? logic::dbOfGain(cb::at<double>(process, S.peak)) : cb::at<float>(process, S.lufs);
        break;
    case CU_AUDIO_PROCESS_PHASE: case CU_AUDIO_PROCESS_FLIP: p.mode = cb::at<int32_t>(process, S.mode); break;
    case CU_AUDIO_PROCESS_RESAMPLE: p.value = cb::at<float>(process, S.rate); break;
    case CU_AUDIO_PROCESS_STRETCH:
        p.value = cb::at<double>(process, S.factor);
        algorithm = nameOfAlgorithm(cb::at(process, S.stretchAlgorithm));
        break;
    case CU_AUDIO_PROCESS_PITCH:
        p.value = cb::at<int32_t>(process, S.semitones) + cb::at<int32_t>(process, S.cents) / 100.0;
        algorithm = nameOfAlgorithm(cb::at(process, S.pitchAlgorithm));
        break;
    default:
        if (void* const curve = logic::hasShape(p.kind) ? cb::at(process, S.curve) : nullptr) {
            p.mode = kindOfShape(curve);
            p.pointCount = static_cast<int32_t>(pointsOf(curve).size());
        }
    }
    abi::copyUtf8Z(p.algorithmUtf8, sizeof p.algorithmUtf8, algorithm);
}

// `f(iface, list, count)`: Cubase's own reader of the list, on the stack.
template <class F> void withList(void* clip, F&& f)
{
    void* room[16]{};
    sym::fn<void*(__fastcall*)(void*, void*, int32_t)>("ProcessHistory::ctor")(room, processesOf(clip), 1);
    void* const iface = reinterpret_cast<char*>(room) + S.list;
    f(iface, static_cast<void*>(room), static_cast<int>(cb::vcall<int64_t>(iface, S.count)));
}
void* processAt(void* iface, int i)
{
    void* const command = cb::vcall<void*>(iface, S.at, static_cast<int64_t>(i));
    return command && cb::isTypeOf(command, "PAudioProcessCommand") ? sym::fn<void*(__fastcall*)(void*)>("PAudioProcessCommand::process")(command) : nullptr;
}

} // namespace

bool resolve(std::string& why)
{
    std::vector<const char*> symbols{ "Cubase::operatorNew", "ProcessItem::ctor", "AudioProcess::rangeOf", "AudioProcess::isEditable", "ProcessItems::ctor", "ProcessHistoryView::ctor",
                                      "ProcessHistory::ctor", "ProcessHistory::state", "PAudioProcessCommand::process", "AudioProcess::addCommands", "AudioProcess::dropCommands", "ProcessSlot::dtor",
                                      "FUID::ctor", "FMemoryStream::ctor", "FString::ctor", "FString::assign", "FString::dtor", "IPtrList::dtor", "MMacroCommand::ctor", "MMacroCommand::add",
                                      "MCommand::execute", "MNode::useCount", "ExecuteJob::make", "CommandQueue::instance", "ComponentRegistry::create", "gComponentRegistry", "InterpolatorHolder::set",
                                      "gStretchAlgorithms", "StretchAlgorithm.iid", "PAudioClip::newVersion", "MAudioClipReplaceCommand::ctor" };
    for (const SlotNeed<Slots>& n : kNeeds) symbols.push_back(n.fn);
    if (!sym::allResolved(symbols.data(), symbols.size(), why)) { why = "missing symbols: " + why; return false; }
    for (const Field& f : kFields)
        if (!requireOff(f.offset, S.*f.slot, why)) return false;
    return okay(S.itemSize, why, "ProcessItem.size", sizeof(Item)) && okay(S.textSize, why, "FString.size", sizeof(Text)) && resolveSlots(S, kNeeds, why);
}

bool busy() { return cb::at(queue(), S.job) != nullptr || cb::at<int64_t>(queue(), S.waiting) != 0; }
bool lastFailed()
{
    constexpr int32_t kDone = 4;
    return cb::at<int32_t>(cb::at(queue(), S.worker), S.state) != kDone;
}

std::vector<CuAudioProcess> listOf(void* clip, double sampleRate)
{
    std::vector<CuAudioProcess> all;
    withList(clip, [&](void* iface, void* list, int count) {
        for (int i = 0; i < count; ++i) {
            CuAudioProcess p{};
            if (!cb::vcall<uint8_t>(iface, S.isActive, static_cast<int64_t>(i))) p.flags |= CU_AUDIO_PROCESS_OFF;
            else if (sym::fn<uint8_t(__fastcall*)(void*, int64_t)>("ProcessHistory::state")(list, i)) p.flags |= CU_AUDIO_PROCESS_NOT_DONE;
            if (void* const process = processAt(iface, i)) {
                void* const command = cb::vcall<void*>(iface, S.at, static_cast<int64_t>(i));
                const auto* name = cb::vcall<const wchar_t*>(command, S.name);
                abi::copyUtf8Z(p.nameUtf8, sizeof p.nameUtf8, name ? narrow(name) : std::string());
                if (sampleRate > 0) {
                    p.startSeconds = static_cast<double>(cb::vcall<int64_t>(command, S.start)) / sampleRate;
                    p.lengthSeconds = static_cast<double>(cb::vcall<int64_t>(command, S.length)) / sampleRate;
                }
                read(process, p);
            }
            all.push_back(p);
        }
    });
    return all;
}

Ref shapeAt(void* clip, int index)
{
    Ref shape;
    withList(clip, [&](void* iface, void*, int count) {
        void* const process = index < count ? processAt(iface, index) : nullptr;
        CuAudioProcess p{};
        if (process) read(process, p);
        void* const curve = logic::hasShape(p.kind) ? cb::at(process, S.curve) : nullptr;
        if (!curve) return;
        cb::vcall<uint32_t>(curve, sym::off("FObject.vslot.addRef", 1));
        shape = Ref(curve);
    });
    return shape;
}

std::vector<std::string> algorithms()
{
    std::vector<std::string> all;
    for (int i = 0, n = algorithmCount(); i < n; ++i) all.push_back(algorithmName(i));
    return all;
}

int  channelsOf(void* clip) { return cb::vcall<int32_t>(clip, S.channels); }
bool hasSound(void* event) { Range r; return rangeOf(event, r); }

Ref newProcess(const CuAudioProcess& p)
{
    for (const logic::ProcessKind& k : logic::kProcessKinds) {
        if (k.kind != p.kind) continue;
        Ref made(sym::fn<void*(__fastcall*)(void*, int32_t, const char*, const char*, int32_t)>("ComponentRegistry::create")(
            *reinterpret_cast<void**>(sym::get("gComponentRegistry")), 0, "Audio Process", k.name, 2));
        return made && write(made.p, p) ? std::move(made) : Ref();
    }
    return {};
}

bool canRun(void* process, void* event, void* clip, std::string& why)
{
    Range r;
    if (!rangeOf(event, r)) return false;
    cb::vcall<void>(process, S.setRange, clip, r.start, r.length, r.tail);
    Text reason;
    if (cb::vcall<uint8_t>(process, S.canRun, reason.get())) return true;
    why = cb::fstringText(reason.get());
    return false;
}

// ------------------------------------------------------------------ a job
Job::Job() : row_(sym::fn<void*(__fastcall*)(void*)>("MMacroCommand::ctor")(zeroed(S.rowSize))) {}

Job::~Job()
{
    if (started_) return;
    for (size_t i = clips_.size(); i-- > 0;) cb::vcall<uint8_t>(clips_[i].p, S.undo);
}

namespace {
void addTo(void* row, void* command)
{
    cb::vcall<uint32_t>(command, sym::off("FObject.vslot.addRef", 1));      // the row takes it
    sym::fn<void(__fastcall*)(void*, void*)>("MMacroCommand::add")(row, command);
}
} // namespace

bool Job::ownClip(void* event, void* clip, const Context& c)
{
    if (sym::fn<int32_t(__fastcall*)(void*, int32_t)>("MNode::useCount")(clip, -1) < 2) return true;
    const Ref own(sym::fn<void*(__fastcall*)(void*)>("PAudioClip::newVersion")(clip));
    if (!own) return false;
    Ref replace(sym::fn<void*(__fastcall*)(void*, void*, void*, void*, uint8_t)>("MAudioClipReplaceCommand::ctor")(zeroed(S.replaceSize), event, c.list(), own.p, 0));
    *reinterpret_cast<uint16_t*>(static_cast<char*>(replace.p) + S.flags) |= 0x80;            // as Cubase
    if (!sym::fn<uint8_t(__fastcall*)(void*)>("MCommand::execute")(replace.p)) return false;
    addTo(row_.p, replace.p);
    clips_.push_back(std::move(replace));
    return true;
}

bool Job::take(void* event, void* clip, std::vector<uint32_t> indexes, const std::vector<Ref>* processes)
{
    const Held items = itemsOf(event), view = viewOf(clip);
    if (!items.object) return false;
    ProcessSlots slots(processes);
    Parameters how;
    how.indexes = { indexes.data(), indexes.data() + indexes.size(), indexes.data() + indexes.size() };
    how.items = items.object;
    how.view = view.object;
    how.slots = slots.get();
    PtrList made{};
    sym::fn<void*(__fastcall*)(PtrList*, void*, uint8_t, Parameters*, void*)>(processes ? "AudioProcess::addCommands" : "AudioProcess::dropCommands")(
        &made, items.object, processes ? 1 : 0, &how, nullptr);
    const size_t count = made.bytes / sizeof(void*);
    for (size_t i = 0; i < count; ++i) commands_.emplace_back(made.data[i]);                  // with their references
    sym::fn<void(__fastcall*)(void*)>("IPtrList::dtor")(&made);
    return count != 0;
}
bool Job::add(void* event, void* clip, const std::vector<Ref>& processes) { return take(event, clip, {}, &processes); }
bool Job::drop(void* event, void* clip, std::vector<uint32_t> indexes) { return take(event, clip, std::move(indexes), nullptr); }

bool Job::start(void* root, const std::u16string& title)
{
    std::vector<void*> all;
    for (const Ref& c : commands_) all.push_back(c.p);
    for (void* command : all) addTo(row_.p, command);
    const PtrList list{ all.data(), all.size() * sizeof(void*), nullptr };
    Text name(reinterpret_cast<const wchar_t*>(title.c_str()));
    void* job[2]{};                       // a std::shared_ptr, whose reference the queue takes
    sym::fn<void*(__fastcall*)(void*, void**, const PtrList*, void*, void**)>("ExecuteJob::make")(job, &row_.p, &list, name.get(), &root);
    void* const to = queue() + S.queue;
    started_ = job[0] && cb::vcall<uint8_t>(to, S.queueAdd, static_cast<void*>(job));
    return started_;
}

} // namespace cucu::service::audio::offline
