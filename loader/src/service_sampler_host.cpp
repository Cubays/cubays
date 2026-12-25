// cubays.exp.sampler: the calls into the plug-in of a Sampler Track. It is a VST 3 plug-in that Cubase brings along ("Sampler
// Track.dll"): its controls are parameters, and its edit controller has one more interface, IVstSampler, by which Cubase itself
// gives it a file, asks for it and hears that it is missing. The envelopes are no parameters; they are in the state it saves.
// Nothing here catches a fault: a read is wrapped by its caller, a write must not be (runtime.h).
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <cwchar>
#include <memory>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include "cubase.h"
#include "log.h"
#include "miniz.h"
#include "model.h"
#include "service_checks.h"
#include "service_plugins_internal.h"
#include "service_sampler_internal.h"
#include "symbols.h"

namespace cucu::service::sampler {

namespace {

using namespace Steinberg;
using namespace Steinberg::Vst;

constexpr int32 kMaxParams = 4096;
constexpr GUID kVstSampler { 0xE3378B5A, 0x7B51, 0x447E, { 0x86, 0xA4, 0xC6, 0xD8, 0x1F, 0xF7, 0x71, 0x06 } };

struct Slots { int32_t load, path, present, resync, holder, frames, rate; } S;

logic::Given g_given;               // see there

IComponent*      componentOf(void* p) { return static_cast<IComponent*>(p); }
IEditController* controllerOf(void* p) { return static_cast<IEditController*>(p); }

bool inSamplerModule(const void* code)
{
    HMODULE m = nullptr;
    wchar_t path[1024];
    if (!code || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(code), &m)) return false;
    const DWORD n = GetModuleFileNameW(m, path, 1024);
    const wchar_t* name = n && n < 1024 ? std::wcsrchr(path, L'\\') : nullptr;
    return name && !_wcsicmp(name + 1, L"Sampler Track.dll");
}

// A state on its way in or out.
class Stream final : public IBStream {
public:
    Stream() = default;
    explicit Stream(const logic::Bytes& from) : bytes(from) {}
    logic::Bytes bytes;

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (!obj) return kInvalidArgument;
        const bool ours = FUnknownPrivate::iidEqual(iid, INLINE_UID_OF(FUnknown)) || FUnknownPrivate::iidEqual(iid, INLINE_UID_OF(IBStream));
        *obj = ours ? static_cast<IBStream*>(this) : nullptr;
        return ours ? kResultOk : kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }       // on the stack of the call
    uint32 PLUGIN_API release() override { return 1; }
    tresult PLUGIN_API read(void* to, int32 count, int32* done) override
    {
        const size_t left = bytes.size() - std::min(at_, bytes.size());
        const size_t n = count > 0 && to ? std::min(left, static_cast<size_t>(count)) : 0;
        if (n) std::memcpy(to, bytes.data() + at_, n);
        at_ += n;
        if (done) *done = static_cast<int32>(n);
        return kResultOk;
    }
    tresult PLUGIN_API write(void* from, int32 count, int32* done) override
    {
        if (done) *done = 0;
        if (!from || count < 0) return kInvalidArgument;
        if (at_ + count > bytes.size()) bytes.resize(at_ + count);
        if (count) std::memcpy(bytes.data() + at_, from, static_cast<size_t>(count));
        at_ += count;
        if (done) *done = count;
        return kResultOk;
    }
    tresult PLUGIN_API seek(int64 by, int32 mode, int64* now) override
    {
        const int64 from = mode == kIBSeekCur ? static_cast<int64>(at_) : mode == kIBSeekEnd ? static_cast<int64>(bytes.size()) : 0;
        if (mode != kIBSeekSet && mode != kIBSeekCur && mode != kIBSeekEnd) return kInvalidArgument;
        at_ = static_cast<size_t>(std::max<int64>(0, from + by));
        if (now) *now = static_cast<int64>(at_);
        return kResultOk;
    }
    tresult PLUGIN_API tell(int64* now) override { if (now) *now = static_cast<int64>(at_); return now ? kResultOk : kInvalidArgument; }
private:
    size_t at_ = 0;
};

using Heap = std::unique_ptr<void, decltype(&mz_free)>;

bool inflated(const logic::Bytes& state, logic::Bytes& document)
{
    size_t at = 0, length = 0, size = 0;
    if (!logic::deflatedPart(state, at, length)) return false;
    const Heap raw(tinfl_decompress_mem_to_heap(state.data() + at, length, &size, TINFL_FLAG_PARSE_ZLIB_HEADER), &mz_free);
    if (!raw || size > logic::kMaxDocument) return false;
    document.assign(static_cast<const uint8_t*>(raw.get()), static_cast<const uint8_t*>(raw.get()) + size);
    return true;
}

bool deflated(const logic::Bytes& document, logic::Bytes& out)
{
    size_t size = 0;
    const Heap packed(tdefl_compress_mem_to_heap(document.data(), document.size(), &size, TDEFL_WRITE_ZLIB_HEADER | TDEFL_DEFAULT_MAX_PROBES), &mz_free);
    if (!packed) return false;
    out.assign(static_cast<const uint8_t*>(packed.get()), static_cast<const uint8_t*>(packed.get()) + size);
    return true;
}

} // namespace

bool resolveHost(std::string& why)
{
    if (!plugins_internal::resolveSharedPrereqs(why)) return false;
    // A Sampler Track has to be there to look at the functions behind the slots: Sampler() does, for every one.
    return requireOff("IVstSampler.vslot.load", S.load, why) && requireOff("IVstSampler.vslot.getPath", S.path, why) &&
           requireOff("IVstSampler.vslot.isFileThere", S.present, why) && requireOff("Effect.vslot.resync", S.resync, why) &&
           requireOff("Effect.compHost", S.holder, why) && requireOff("CompHost.blockFrames", S.frames, why) && requireOff("CompHost.sampleRate", S.rate, why);
}

uint64_t Sampler::id() const
{
    uint64_t id = 0;
    cb::deviceInstanceId(dev_, &id);
    return id;
}

void Sampler::given(const logic::Bytes& sound) const { g_given.put(component_, id(), GetTickCount64(), settleMs(), sound); }

Sampler::Stretch Sampler::stretch() const
{
    void* holder = nullptr;
    Stretch s;
    const bool known = hooks::safeCopy(static_cast<const char*>(dev_) + S.holder, &holder, sizeof holder) && holder &&
                       hooks::safeCopy(static_cast<const char*>(holder) + S.frames, &s.frames, sizeof s.frames) && hooks::safeCopy(static_cast<const char*>(holder) + S.rate, &s.rate, sizeof s.rate);
    return known ? s : Stretch();
}

uint32_t Sampler::settleMs() const { return logic::settleMs(stretch().frames, stretch().rate); }

Sampler::Sampler(CuTrack track)
{
    dev_ = plugins_internal::instrumentOfChannel(model::channelOfTrack(track));
    if (!dev_ || plugins_internal::isDevInSynthSetFx(dev_) || !plugins_internal::pluginInterfaces(dev_, &component_, &controller_)) return;
    void* vt = nullptr;
    if (!hooks::safeCopy(controller_, &vt, sizeof vt) || !inSamplerModule(vt)) return;
    void* p = nullptr;
    if (controllerOf(controller_)->queryInterface(reinterpret_cast<const char*>(&kVstSampler), &p) != kResultOk || !p) return;
    void* const* slots = *static_cast<void* const* const*>(p);
    if (inSamplerModule(slots[S.load]) && inSamplerModule(slots[S.path]) && inSamplerModule(slots[S.present])) iface_ = p;
    else static_cast<FUnknown*>(p)->release();
}

Sampler::~Sampler() { if (iface_) static_cast<FUnknown*>(iface_)->release(); }

std::string Sampler::file() const
{
    const char16_t* path = cb::vcall<const char16_t*>(iface_, S.path);
    return path ? narrow(reinterpret_cast<const wchar_t*>(path)) : std::string();
}

bool Sampler::fileMissing() const { return cb::vcall<int32_t>(iface_, S.present) == 0; }

Sampler::Loaded Sampler::load(const std::u16string& path, State& now)
{
    if (cb::vcall<int32_t>(iface_, S.load, path.c_str()) != 0) return Loaded::Refused;
    const Stretch audio = stretch();
    const uint32_t each = logic::lookMs(audio.frames, audio.rate), most = logic::giveUpMs(audio.frames, audio.rate);
    const ULONGLONG from = GetTickCount64();
    const char16_t* taken = cb::vcall<const char16_t*>(iface_, S.path);
    logic::Arrival arrival(taken ? taken : u"");
    for (bool in = false; !in;) {                   // only the plug-in knows what the new sound comes with
        if (GetTickCount64() - from >= most) return Loaded::NotTaken;
        Sleep(each);
        Stream sound;
        logic::Bytes document;
        in = componentOf(component_)->getState(&sound) == kResultOk && inflated(sound.bytes, document) && arrival.look(document);
        now.sound = std::move(sound.bytes);
    }
    given(now.sound);
    Stream sound(now.sound), editor;
    controllerOf(controller_)->setComponentState(&sound);          // it would get the new values by a message, later
    if (controllerOf(controller_)->getState(&editor) == kResultOk) now.editor = std::move(editor.bytes);
    resync();
    return Loaded::Yes;
}

// Cubase's own copy of the parameters still has the old values after a state.
void Sampler::resync() const { cb::vcall<uint64_t>(dev_, S.resync, uint8_t{ 1 }, uint8_t{ 1 }, uint8_t{ 0 }); }

bool Sampler::has(const logic::Control& c) const
{
    IEditController* ec = controllerOf(controller_);
    for (int32 i = 0, n = std::min(ec->getParameterCount(), kMaxParams); i < n; ++i) {
        ParameterInfo info{};
        if (ec->getParameterInfo(i, info) == kResultOk && info.id == c.param) return narrow(reinterpret_cast<const wchar_t*>(info.title)) == c.title;
    }
    return false;
}

logic::Range Sampler::rangeOf(const logic::Control& c) const
{
    IEditController* ec = controllerOf(controller_);
    return { logic::tidy(ec->normalizedParamToPlain(c.param, 0)), logic::tidy(ec->normalizedParamToPlain(c.param, 1)) };
}

double Sampler::get(uint32_t param) const { return controllerOf(controller_)->getParamNormalized(param); }
double Sampler::get(const logic::Control& c) const { return logic::tidy(controllerOf(controller_)->normalizedParamToPlain(c.param, get(c.param))); }

std::string Sampler::textOf(const logic::Control& c, double value) const
{
    IEditController* ec = controllerOf(controller_);
    String128 text{};
    if (ec->getParamStringByValue(c.param, ec->plainParamToNormalized(c.param, value), text) != kResultOk) return {};
    text[127] = 0;
    return narrow(reinterpret_cast<const wchar_t*>(text));
}

bool Sampler::read(State& out) const
{
    Stream sound, editor;
    if (const logic::Bytes* given = g_given.find(component_, id(), GetTickCount64())) sound.bytes = *given;
    else if (componentOf(component_)->getState(&sound) != kResultOk || sound.bytes.empty()) return false;
    if (controllerOf(controller_)->getState(&editor) != kResultOk) editor.bytes.clear();
    out = { std::move(sound.bytes), std::move(editor.bytes) };
    return true;
}

bool Sampler::write(const State& state) const
{
    Stream sound(state.sound), again(state.sound), editor(state.editor);
    if (componentOf(component_)->setState(&sound) != kResultOk) return false;
    given(state.sound);
    controllerOf(controller_)->setComponentState(&again);
    if (!state.editor.empty()) controllerOf(controller_)->setState(&editor);
    resync();
    return true;
}

bool Sampler::kept(logic::Bytes& out) const
{
    State now;
    TUID plugin{};
    logic::Bytes document, packed;
    if (!read(now) || componentOf(component_)->getControllerClassId(plugin) != kResultOk || !inflated(now.sound, document) || !deflated(document, packed)) return false;
    out = logic::keep(reinterpret_cast<const uint8_t(&)[16]>(plugin), logic::stateWith(now.sound, packed));      // packed here, whoever wrote it: the same is the same byte for byte
    return true;
}

bool Sampler::fromKept(const void* data, size_t size, State& out) const
{
    State now;
    TUID plugin{};
    logic::Bytes document;
    logic::Place path;
    out = {};
    return read(now) && componentOf(component_)->getControllerClassId(plugin) == kResultOk &&
           logic::kept(static_cast<const uint8_t*>(data), size, reinterpret_cast<const uint8_t(&)[16]>(plugin), now.sound, out.sound) && inflated(out.sound, document) &&
           logic::Document(document).find(logic::kParams, logic::kAmpPoints, path);
}

bool Sampler::readEnvelope(logic::Envelope& out) const
{
    State state;
    logic::Bytes document, blob;
    return read(state) && inflated(state.sound, document) && logic::envelopeIn(document, blob) && logic::readEnvelope(blob, out);
}

bool Sampler::rewrite(const std::function<bool(logic::Bytes&)>& change) const
{
    State state;
    logic::Bytes document, packed;
    if (!read(state) || !inflated(state.sound, document) || !change(document) || !deflated(document, packed)) return false;
    return write({ logic::stateWith(state.sound, packed), {} });
}

bool Sampler::writeEnvelope(const logic::Envelope& e) const
{
    return rewrite([&](logic::Bytes& document) { return logic::putEnvelope(document, logic::writeEnvelope(e)); });
}

bool Sampler::set(const Values& values) const
{
    return rewrite([&](logic::Bytes& document) {
        return std::all_of(values.begin(), values.end(), [&](const auto& v) { return logic::putControl(document, *v.first, v.second, textOf(*v.first, v.second)); });
    });
}

} // namespace cucu::service::sampler
