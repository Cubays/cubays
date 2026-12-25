// The calls of cubays.exp.mixdown into Cubase: its own export, started where the button of its window starts it, with settings, progress and
// error window of ours. Read in Cubase 16.0.10.208 and tried in it.
#include <windows.h>
#include <cstring>
#include <iterator>
#include <utility>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "runtime.h"
#include "service_checks.h"
#include "service_mixdown_host.h"
#include "service_mixdown_logic.h"
#include "service_mixer_internal.h"
#include "service_song_host.h"
#include "symbols.h"

namespace cucu::service::mixdown {

namespace {

const char* const kSymbols[] = {
    "AudioExport::run", "AudioExportModel::ctor", "AudioExportModel::setFolder", "AudioExportModel::setName", "AudioExportModel::setFileType",
    "AudioExportModel::addChannel", "AudioExportModel::setMultiple", "AudioExportModel::setEffects", "AudioExportModel::setDepth", "AudioExportModel::setRate",
    "AudioExportModel::setOwnFormat", "AudioExportJob::make", "DoExportParameters::ctor", "ProgressUIHandler::ctor", "ProgressUIHandler::open",
    "ProgressUIHandler::close", "PAudioExport::ctor", "PAudioExport::sourceOf", "PAudioExport::speakersOf", "SpeakerArrangement::dtor",
    "RenderOptions::ctor", "CmList::at", "gAlertProvider", "gVstMixer", "Alert::dialog", "FString::ctor", "FString::assign", "FString::dtor",
    "Cubase::operatorNew",
};

struct Offsets {
    int32_t modelSize, modelRefs, modelEffects, paramsSize, conflicts, handler, progress, noQuestion, start, end;
    int32_t handlerSize, handlerProgress, handlerIface, cancelled, update, finish, listen, unlisten, exporterSize, exporterIface, listener;
    int32_t path, release, count, fileName, fileFolder, stringSize;
} O;

constexpr struct { int32_t Offsets::*to; const char* name; } kOffsets[] = {
    { &Offsets::modelSize, "AudioExportModel.size" }, { &Offsets::modelRefs, "AudioExportModel.references" },
    { &Offsets::modelEffects, "AudioExportModel.effects" }, { &Offsets::paramsSize, "DoExportParameters.size" },
    { &Offsets::conflicts, "DoExportParameters.conflicts" }, { &Offsets::handler, "DoExportParameters.handler" },
    { &Offsets::progress, "DoExportParameters.progress" }, { &Offsets::noQuestion, "DoExportParameters.noRealTimeQuestion" },
    { &Offsets::start, "DoExportParameters.start" }, { &Offsets::end, "DoExportParameters.end" },
    { &Offsets::handlerSize, "ProgressUIHandler.size" }, { &Offsets::handlerProgress, "ProgressUIHandler.progress" },
    { &Offsets::handlerIface, "ProgressUIHandler.handler" }, { &Offsets::cancelled, "IProgress.cancelled" },
    { &Offsets::update, "IProgress.vslot.update" }, { &Offsets::finish, "IProgress.vslot.end" },
    { &Offsets::listen, "IProgress.vslot.addListener" }, { &Offsets::unlisten, "IProgress.vslot.removeListener" },
    { &Offsets::exporterSize, "PAudioExport.size" }, { &Offsets::exporterIface, "PAudioExport.exporter" },
    { &Offsets::listener, "IAudioExporter.listener" }, { &Offsets::path, "FNode.vslot.getPath" },
    { &Offsets::release, "IReference.vslot.release" }, { &Offsets::count, "CmContainer.vslot.count" },
    { &Offsets::fileName, "FNPath.vslot.getName" }, { &Offsets::fileFolder, "FNPath.vslot.getPath" }, { &Offsets::stringSize, "FString.size" },
};

constexpr int32_t kUniqueNames = 1;       // DoExportParameters.conflicts: 0 asks, 1 finds a free name, 2 replaces
constexpr int32_t kWithWindow = 1;        // ProgressUIHandler::open

template <class T> T& field(void* object, int32_t at) { return *reinterpret_cast<T*>(static_cast<char*>(object) + at); }

void* zeroed(int32_t bytes)
{
    void* p = sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(bytes));
    std::memset(p, 0, static_cast<size_t>(bytes));                   // as Cubase does before each of these constructors
    return p;
}

// Text for a function of Cubase that takes an FString by value: that function destroys it.
void give(const char* function, void* self, const std::wstring& text)
{
    std::vector<uint64_t> room((static_cast<size_t>(O.stringSize) + 7) / 8);
    sym::fn<void*(__fastcall*)(void*)>("FString::ctor")(room.data());
    sym::fn<void*(__fastcall*)(void*, const wchar_t*, int32_t, uint8_t)>("FString::assign")(room.data(), text.c_str(), -1, 1);
    sym::fn<void(__fastcall*)(void*, void*)>(function)(self, room.data());
}

// These classes of Cubase have their reference count in a virtual base, which the second pointer of the object leads to.
void release(void* object)
{
    char* at = static_cast<char*>(object) + sizeof(void*);
    cb::vcall<uint32_t>(at + cb::at<int32_t*>(at, 0)[1], O.release);
}

// ------------------------------------------------------------------ what Cubase calls while it exports
std::string g_text;                       // the first thing it wanted to say
const Told* g_told = nullptr;
void* g_handler = nullptr;                // of the export that runs
bool g_waits = false;                     // Order::waits of it

struct Request { int32_t kind; std::wstring text; std::wstring button[3]; bool notAgain; void* context; };       // as alertChoose of cubase.cpp has them
struct Answer { int32_t code; void* object; uint8_t notAgain; uint8_t pad[7]; };
void** alertProvider() { return reinterpret_cast<void**>(sym::get("gAlertProvider")); }
void* g_cubases = nullptr;                // its own provider; null: it has not made one yet

// Stands where Cubase finds its message window. A message of the export is kept instead of shown: nobody may be there to close it. A question
// has buttons and is not of the export, which is told beforehand all it could ask: Cubase puts it itself.
struct Dialog {
    virtual Answer* show(Answer* out, const Request* in)
    {
        if (!in->button[1].empty()) {
            void** const provider = alertProvider();
            void* const ours = std::exchange(*provider, g_cubases);
            void* const dialog = sym::fn<void*(__fastcall*)(char)>("Alert::dialog")(0);
            cb::vcall<Answer*>(dialog, 0, out, in);
            g_cubases = std::exchange(*provider, ours);
            return out;
        }
        if (g_text.empty()) g_text = narrow(in->text);
        *out = {};
        out->code = in->button[0].empty() ? 0 : 1;
        return out;
    }
} g_dialog;
struct Provider {
    virtual void* unused() { return nullptr; }
    virtual void* dialog() { return &g_dialog; }
} g_provider;

// Between the exporter and Cubase's progress window.
struct Between {
    void* inner = nullptr;
    virtual void  begin(int32_t from, int32_t end, int32_t at) { if (g_told->pass) g_told->pass(from, end); cb::vcall<void>(inner, 0, from, end, at); }
    virtual void  step(int32_t at) { if (g_told->at) g_told->at(at); cb::vcall<void>(inner, O.update, at); }
    virtual void  end(int32_t at) { cb::vcall<void>(inner, O.finish, at); }
    virtual void* listen(void* who) { return cb::vcall<void*>(inner, O.listen, who); }
    virtual void* unlisten(void* who) { return cb::vcall<void*>(inner, O.unlisten, who); }
} g_between;

// Whom an exporter tells about its files. In Cubase that is the export window, which takes them into the Pool.
struct Listener {
    std::vector<std::wstring> files;
    virtual void* none0() { return nullptr; }
    virtual void* none1() { return nullptr; }
    virtual void* none2() { return nullptr; }
    virtual void* none3() { return nullptr; }
    virtual void* none4() { return nullptr; }
    virtual void* none5() { return nullptr; }
    virtual void* made(void* list, void*)
    {
        const int32_t n = cb::vcall<int32_t>(list, O.count);
        for (int32_t i = 0; i < n; ++i) {
            void* path = sym::fn<void*(__fastcall*)(void*, int32_t)>("CmList::at")(list, i);
            files.push_back(widen(cb::fstringText(cb::vcall<void*>(path, O.fileFolder)) + cb::fstringText(cb::vcall<void*>(path, O.fileName))));
        }
        return nullptr;
    }
    virtual void* answered(int32_t) { return nullptr; }
};

// ------------------------------------------------------------------ the second of waiting
// Before and after each pass the exporter stops the audio engine and sleeps for a second, by an option its Render in Place does not set. It
// helps where something has just sounded: a plug-in that lets its sound ring out through the reset would have it in the file. The service
// sees to that by itself (kRingOutMs), without holding up Cubase; between two passes the sleep makes no difference. The object with the
// options lives inside the export, so it is met in its constructor, and only while an export of ours runs.
using OptionsFn = void* (__fastcall*)(void*, void*, void*, void*, uint8_t, void*);
OptionsFn g_optionsOrig = nullptr;
void* __fastcall hkOptions(void* self, void* bus, void* progress, void* handler, uint8_t wait, void* more)
{
    return g_optionsOrig(self, bus, progress, handler, g_handler && !g_waits ? static_cast<uint8_t>(0) : wait, more);
}
void withoutWaiting()
{
    static bool tried = false;
    if (std::exchange(tried, true)) return;
    const hooks::HookSpec spec{ sym::get("RenderOptions::ctor"), reinterpret_cast<void*>(&hkOptions), reinterpret_cast<void**>(&g_optionsOrig), "RenderOptions::ctor" };
    if (!hooks::installCoreBatch(&spec, 1, "cubays.exp.mixdown", false)) CU_LOGW("cubays.exp.mixdown: each pass takes two seconds longer, the hook is not there");
}

struct Job { void* job; int32_t number; };
uint32_t runWith(void* jobs, void* params, void* exporter)
{
    void** const provider = alertProvider();
    g_cubases = std::exchange(*provider, static_cast<void*>(&g_provider));
    __try { return sym::fn<uint32_t(__fastcall*)(void*, void*, void*)>("AudioExport::run")(jobs, params, exporter); }
    __finally {
        *provider = std::exchange(g_cubases, nullptr);
        g_handler = nullptr;
        g_told = nullptr;
    }
}

} // namespace

bool resolveHost(std::string& why)
{
    if (!sym::allResolved(kSymbols, std::size(kSymbols), why)) { why = "missing symbols: " + why; return false; }
    for (const auto& o : kOffsets) if (!requireOff(o.name, O.*o.to, why)) return false;
    return true;
}

bool findChannel(uint64_t id, Channel& out)
{
    const mixer_internal::Channel ch = mixer_internal::channelOfDevice(mixer_internal::channelDeviceById(id));
    if (!ch.dev) return false;
    out.device = ch.dev;
    out.name = mixer_internal::nameOf(ch);
    out.exports = !ch.midi && !cb::isTypeOfCached(ch.dev, "VSTInputChannel") && !cb::isTypeOfCached(ch.dev, "VSTVCAChannel");
    return true;
}

uint64_t clock() { return GetTickCount64(); }
bool playing() { return song::Transport().playing(); }
void stopPlaying() { song::Transport().stop(); }

int widthOf(void* channel, int32_t effects)
{
    // What the exporter does with the channel before it opens a file; it reads nothing but the effects mode of the settings.
    std::vector<uint64_t> model((static_cast<size_t>(O.modelSize) + 7) / 8);
    field<int32_t>(model.data(), O.modelEffects) = effects;
    void* const source = sym::fn<void*(__fastcall*)(void*, void*, void*)>("PAudioExport::sourceOf")(nullptr, channel, model.data());
    struct { const int32_t* begin; const int32_t* end; void* more[9]; } speakers{};
    sym::fn<void*(__fastcall*)(void*, void*, uint8_t)>("PAudioExport::speakersOf")(&speakers, source ? source : channel, effects == CU_MIXDOWN_DRY);
    const auto width = static_cast<int>(speakers.end - speakers.begin);
    sym::fn<void(__fastcall*)(void*)>("SpeakerArrangement::dtor")(&speakers);
    return width;
}

Made run(const Order& order, const Told& told)
{
    withoutWaiting();
    void* const mixer = *reinterpret_cast<void**>(sym::get("gVstMixer"));
    void* const model = sym::fn<void*(__fastcall*)(void*, int32_t)>("AudioExportModel::ctor")(zeroed(O.modelSize), 1);
    give("AudioExportModel::setFolder", model, order.folder);
    give("AudioExportModel::setName", model, L"stem");
    give("AudioExportModel::setFileType", model, L"wav");
    for (void* channel : order.channels) {
        std::vector<uint64_t> path((static_cast<size_t>(O.stringSize) + 7) / 8);
        sym::fn<void*(__fastcall*)(void*)>("FString::ctor")(path.data());
        cb::vcall<uint8_t>(channel, O.path, static_cast<void*>(path.data()), mixer);
        sym::fn<void(__fastcall*)(void*, void*)>("AudioExportModel::addChannel")(model, path.data());
    }
    sym::fn<void(__fastcall*)(void*, uint8_t)>("AudioExportModel::setMultiple")(model, order.channels.size() > 1);
    sym::fn<void(__fastcall*)(void*, int32_t)>("AudioExportModel::setEffects")(model, order.effects);
    // Rate and depth of the model itself, not those of an encoder's settings.
    sym::fn<void(__fastcall*)(void*, uint8_t)>("AudioExportModel::setOwnFormat")(model, 1);
    sym::fn<void(__fastcall*)(void*, int32_t)>("AudioExportModel::setDepth")(model, depthCode(order.bits));
    sym::fn<void(__fastcall*)(void*, double)>("AudioExportModel::setRate")(model, order.rate);

    void* const handler = sym::fn<void*(__fastcall*)(void*, int32_t)>("ProgressUIHandler::ctor")(zeroed(O.handlerSize), 1);
    sym::fn<void(__fastcall*)(void*, int32_t, void*)>("ProgressUIHandler::open")(handler, kWithWindow, nullptr);
    g_between.inner = static_cast<char*>(handler) + O.handlerProgress;

    // Its longest tail stays 0: with several channels Cubase ends the tail of all as soon as one is silent.
    void* const params = sym::fn<void*(__fastcall*)(void*, void*, int32_t)>("DoExportParameters::ctor")(zeroed(O.paramsSize), model, 1);
    field<int32_t>(params, O.conflicts) = kUniqueNames;
    field<void*>(params, O.handler) = static_cast<char*>(handler) + O.handlerIface;
    field<void*>(params, O.progress) = &g_between;
    field<uint8_t>(params, O.noQuestion) = 1;                       // a project that needs real time gets it without being asked about
    field<double>(params, O.start) = order.start;
    field<double>(params, O.end) = order.end;

    void* const exporter = sym::fn<void*(__fastcall*)(void*)>("PAudioExport::ctor")(zeroed(O.exporterSize));
    Listener listener;
    field<void*>(exporter, O.exporterIface + O.listener) = &listener;                 // not owned

    void* counted = model;                                           // the job takes this reference over
    InterlockedIncrement(&field<LONG>(model, O.modelRefs));
    void* whenDone[8]{};                                             // an empty std::function
    Job job{ nullptr, 0 };
    sym::fn<void*(__fastcall*)(void*, void*, void*)>("AudioExportJob::make")(&job.job, &counted, whenDone);
    void* jobs[3]{ &job, &job + 1, &job + 1 };                       // a std::vector, only read

    g_text.clear();
    g_told = &told;
    g_handler = handler;
    g_waits = order.waits;
    Made made;
    made.done = runWith(jobs, params, static_cast<char*>(exporter) + O.exporterIface) == 0;
    made.cancelled = cb::at<uint8_t>(g_between.inner, O.cancelled) != 0;
    made.files = std::move(listener.files);
    made.text = std::exchange(g_text, {});

    sym::fn<void(__fastcall*)(void*)>("ProgressUIHandler::close")(handler);
    field<void*>(exporter, O.exporterIface + O.listener) = nullptr;
    cb::vcall<uint32_t>(job.job, O.release);
    release(params);
    cb::vcall<uint32_t>(exporter, O.release);
    release(handler);
    release(model);
    return made;
}

void cancelRun()
{
    if (g_handler) field<uint8_t>(g_between.inner, O.cancelled) = 1;
}

} // namespace cucu::service::mixdown
