// cubays.exp.song: an audio file into the Pool and as an event onto a track, with the functions Cubase's own import uses. Its
// project plug-in (request "CreateTracks") is not used for it: that one puts an empty event on the track and gives it the clip
// after that, so Undo takes the clip out of the event first, and a Sample Editor that shows the event then crashes.
#include "cubase.h"
#include "service_checks.h"
#include "service_song_host.h"
#include "symbols.h"

namespace cucu::service::song {

namespace {

struct {
    int32_t contextIface, contextProject, pathSize, clipFlags, clipFormat, clipTempo, tempo, update, macroSize;
} O;

// How the Pool takes a file in (Media::Pool::Services::ImportSettings), as Cubase fills it for what it has rendered itself.
struct PoolImport {
    void*       layout = nullptr;
    uint32_t    asked = 0x01000000;
    uint16_t    none = 0;
    uint16_t    options = 5;
    const char* className = "PAudioClip";
    void*       rest[2]{};
};

// In PMediaDescriptor's flags: the Pool puts a copy into the project, in the project's sample rate, and asks nothing.
constexpr uint32_t kCopyIntoProject = 0x40;

void* mainOf(const Ref& context) { return static_cast<char*>(context.p) - O.contextIface; }
void* rootOf(void* project)
{
    const Ref top = arrange::contextFor(project, nullptr);
    return top ? cb::vcall<void*>(mainOf(top), O.contextProject) : nullptr;
}
void* poolOf(void* project)
{
    void* root = rootOf(project);
    return root ? sym::fn<void*(__fastcall*)(void*)>("MRoot::pool")(root) : nullptr;
}

bool follows(void* clip) { return *cb::vcall<const int32_t*>(clip, O.clipFormat) == 0; }

} // namespace

Ref pathObject(const std::u16string& path)
{
    void* room = sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(O.pathSize));
    Ref object(sym::fn<void*(__fastcall*)(void*, uint16_t)>("FNPath::ctor")(room, uint16_t(0)));
    sym::fn<uint8_t(__fastcall*)(void*, const char16_t*, uint16_t)>("FPath::setPath")(object.p, path.c_str(), 0);
    return object;
}

bool resolveClips(std::string& why)
{
    const char* const symbols[] = { "Cubase::operatorNew", "FNPath::ctor", "FPath::setPath", "gClassConverter", "ClassConverter::convert",
                                    "MRoot::pool", "MRoot::sampleRate", "PPool::importOne", "MAudioEditMethods::newEvent",
                                    "PAudioClip::frames", "PAudioClip::sampleRate", "PAudioClip::clone", "PPool::add",
                                    "PAudioClip::setFollowTempo", "PAudioClip::slices", "MMacroCommand::ctor", "MCommand::execute", "MNode::useCount" };
    if (!sym::allResolved(symbols, std::size(symbols), why)) { why = "missing symbols: " + why; return false; }
    return requireOff("MEditContext.iface", O.contextIface, why) && requireOff("MEditContext.vslot.getProject", O.contextProject, why) &&
           requireOff("FNPath.size", O.pathSize, why) && requireOff("PMediaDescriptor.flags", O.clipFlags, why) &&
           requireOff("PAudioClip.vslot.timeFormat", O.clipFormat, why) && requireOff("MMacroCommand.size", O.macroSize, why) &&
           requireOff("PAudioClip.iaudioClip", O.clipTempo, why) && requireOff("IAudioClip.vslot.getTempo", O.tempo, why) && requireOff("FObject.vslot.deferUpdate", O.update, why);
}

double projectRate(void* project)
{
    void* root = rootOf(project);
    return root ? sym::fn<double(__fastcall*)(void*)>("MRoot::sampleRate")(root) : 0;
}

void* importClip(void* project, const std::u16string& path, bool copy)
{
    void* const pool = poolOf(project);
    if (!pool) return nullptr;
    const Ref file = pathObject(path);
    const Ref clip(sym::fn<void*(__fastcall*)(void*, void*, const char*)>("ClassConverter::convert")(
        *reinterpret_cast<void**>(sym::get("gClassConverter")), file.p, "PAudioClip"));
    if (!clip) return nullptr;
    if (copy) *reinterpret_cast<uint32_t*>(static_cast<char*>(clip.p) + O.clipFlags) |= kCopyIntoProject;
    PoolImport how;
    // Without a copy the Pool takes the file where it is, whatever the preferences say.
    return sym::fn<void*(__fastcall*)(void*, void*, uint8_t, PoolImport*)>("PPool::importOne")(pool, clip.p, copy ? 0 : 1, &how);
}

bool canFollow(void* clip)
{
    return cb::vcall<double>(static_cast<char*>(clip) + O.clipTempo, O.tempo) > 0 && !sym::fn<void*(__fastcall*)(void*)>("PAudioClip::slices")(clip);
}

void* clipThatFollows(void* project, void* clip, bool wanted)
{
    if (follows(clip) == wanted) return clip;
    if (sym::fn<int32_t(__fastcall*)(void*, int32_t)>("MNode::useCount")(clip, -1) > 0) {
        void* const pool = poolOf(project);
        void* const version = pool ? sym::fn<void*(__fastcall*)(void*)>("PAudioClip::clone")(clip) : nullptr;
        clip = version ? sym::fn<void*(__fastcall*)(void*, void*, void*)>("PPool::add")(pool, version, nullptr) : nullptr;
        if (!clip || follows(clip) == wanted) return clip;
    }
    void* const room = sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(O.macroSize));
    const Ref steps(sym::fn<void*(__fastcall*)(void*)>("MMacroCommand::ctor")(room));
    if (!sym::fn<uint8_t(__fastcall*)(void*, void*, uint8_t)>("PAudioClip::setFollowTempo")(clip, steps.p, wanted ? 1 : 0)) return nullptr;
    sym::fn<uint8_t(__fastcall*)(void*)>("MCommand::execute")(steps.p);
    cb::vcall<void>(clip, O.update, static_cast<int32_t>(1));      // an open Pool window
    return follows(clip) == wanted ? clip : nullptr;
}

double clipRate(void* clip) { return sym::fn<float(__fastcall*)(void*)>("PAudioClip::sampleRate")(clip); }
double clipSeconds(void* clip)
{
    const double rate = clipRate(clip);
    return rate > 0 ? static_cast<double>(sym::fn<int64_t(__fastcall*)(void*)>("PAudioClip::frames")(clip)) / rate : 0;
}

Ref newAudioEvent(const Ref& trackContext, void* clip, double seconds)
{
    void* context = mainOf(trackContext);
    void* event = sym::fn<void*(__fastcall*)(void*, void*, void*, double)>("MAudioEditMethods::newEvent")(nullptr, context, clip, seconds);
    if (!event) return Ref();
    Ref object(arrange::objectOfEvent(event));
    return arrange::putOnTop(object.p, trackContext) ? std::move(object) : Ref();
}

} // namespace cucu::service::song
