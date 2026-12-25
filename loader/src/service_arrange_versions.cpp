// cubays.exp.arrange: Cubase's Track Versions. A track keeps a list of them; each has the parts of the whole track, and the
// track plays and shows the active one. Making, naming, switching and removing one go through Cubase's own commands, each of which
// puts one step into Edit History, where the open group of the edit takes it in.
#include "cubase.h"
#include "service_arrange_internal.h"
#include "symbols.h"

namespace cucu::service::arrange {

namespace {

struct {
    int32_t name, id, switchSize, removeSize;
    int32_t renameTrack, renameIndex, renameTo;
} O;

// What Cubase's functions for its version menu are given: the tracks to do it for. Ours is always one. In the order of the
// slots of MFilteredTrackGroupFromPTrackLists, which the menu command passes (0x2E257B0).
struct OneTrack {
    explicit OneTrack(void* event) : event_(event) {}
    virtual void* destroy(uint32_t) { return this; }
    virtual void group(void*) {}
    virtual void add(void*) {}
    virtual void* at(int32_t) { return event_; }
    virtual int32_t count() { return 1; }
    virtual uint8_t each(void* action)
    {
        cb::vcall<uint8_t>(action, 1, event_);             // cubase-number-ok: the only function of an IFunctor behind its destructor
        return 1;
    }

private:
    void* event_;
};

bool push(void* command, const char16_t* title)
{
    const bool done = sym::fn<uint8_t(__fastcall*)(void*, const char16_t*, void*)>("MCommand::pushToHistory")(command, title, cb::activeRoot()) != 0;
    release(command);                                    // Edit History has its own reference
    return done;
}

template <class... A> bool run(const char* constructor, int32_t size, const char16_t* title, A... args)
{
    void* memory = sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(size));
    return push(sym::fn<void*(__fastcall*)(void*, A...)>(constructor)(memory, args...), title);
}

} // namespace

bool resolveVersions(std::string& why)
{
    const char* const symbols[] = { "MTrackEvent::versionCount", "MTrackEvent::versionAt", "MTrackEvent::activeVersion", "TrackVersions::create",
                                    "TrackVersions::mayChange", "MSwapNodesCommand::ctor", "MRemoveTrackVariationCommand::ctor",
                                    "MRenameTrackVariationCommand::make", "FString::assign", "MCommand::pushToHistory", "Cubase::operatorNew" };
    if (!sym::allResolved(symbols, std::size(symbols), why)) { why = "missing symbols: " + why; return false; }
    return requireOff("MTrackVariation.name", O.name, why) && requireOff("MTrackVariation.id", O.id, why) &&
           requireOff("MSwapNodesCommand.size", O.switchSize, why) && requireOff("MRemoveTrackVariationCommand.size", O.removeSize, why) &&
           requireOff("MRenameTrackVariationCommand.track", O.renameTrack, why) && requireOff("MRenameTrackVariationCommand.index", O.renameIndex, why) &&
           requireOff("MRenameTrackVariationCommand.name", O.renameTo, why);
}

int32_t versionCount(void* track) { return sym::fn<int32_t(__fastcall*)(void*)>("MTrackEvent::versionCount")(eventOfObject(track)); }

int32_t activeVersion(void* track)
{
    if (versionCount(track) < 2) return 0;
    int32_t index = -1;
    sym::fn<void*(__fastcall*)(void*, int32_t*)>("MTrackEvent::activeVersion")(eventOfObject(track), &index);
    return index;
}

// Not for a track without versions: Cubase would make the list for it.
bool readVersion(void* track, int32_t index, std::string& name, int32_t& id)
{
    void* version = sym::fn<void*(__fastcall*)(void*, int32_t)>("MTrackEvent::versionAt")(eventOfObject(track), index);
    if (!version) return false;
    name = cb::fstringText(static_cast<char*>(version) + O.name);
    id = cb::at<int32_t>(version, O.id);
    return true;
}

bool mayChangeVersions(void* track)
{
    char asked = 1;                                      // it has said why already: it only answers then, without a message
    return sym::fn<uint8_t(__fastcall*)(char*, void*, const char16_t*)>("TrackVersions::mayChange")(&asked, eventOfObject(track), u"") != 0;
}

bool newVersion(void* track, bool copy)
{
    OneTrack one(eventOfObject(track));
    return sym::fn<int32_t(__fastcall*)(OneTrack*, int32_t)>("TrackVersions::create")(&one, copy ? 0 : 2) == 1;
}

bool switchVersion(void* track, int32_t index)
{
    return run<void*, int32_t>("MSwapNodesCommand::ctor", O.switchSize, u"Switch Track Version", eventOfObject(track), index);
}

// What the version menu of the Inspector does with the name typed into it (0x1F92280), which is that of the active version. The
// command goes by the index, so it takes any of them; undone, it puts the old name back into the same one.
bool renameVersion(void* track, int32_t index, const std::u16string& name)
{
    char* command = sym::fn<char*(__fastcall*)()>("MRenameTrackVariationCommand::make")();
    if (!command) return false;
    *reinterpret_cast<void**>(command + O.renameTrack) = eventOfObject(track);
    *reinterpret_cast<int32_t*>(command + O.renameIndex) = index;
    sym::fn<void*(__fastcall*)(void*, const char16_t*, int32_t, uint8_t)>("FString::assign")(command + O.renameTo, name.c_str(), -1, 1);
    return push(command, u"Rename Track Version");
}

bool removeVersion(void* track, int32_t index)
{
    return run<void*, int32_t>("MRemoveTrackVariationCommand::ctor", O.removeSize, u"Delete Track Version", eventOfObject(track), index);
}

} // namespace cucu::service::arrange
