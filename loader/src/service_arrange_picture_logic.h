#pragma once
// Pure half of trackContent (service_arrange_content.cpp): the picture of a track, every value Cubase would save of it. One is
// kept of each track the service made; is there something on the track now that is not in it, or not the same? No Cubase;
// exercised by loader/selftest/service_arrange_content_selftest.cpp.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include "service_arrange_content_logic.h"

namespace cucu::service::arrange::logic {

// ---- what does not count ----
// Values that change although nobody worked on the track, or that the caller sees elsewhere. Everything else counts, also
// what is not known here: an entry that is missing keeps a track that could go, one that is too wide loses work of the user.
// So an entry is one path, with its condition. "device" is the track's device node, "channel" its mixer channel (a MIDI
// track has only "device"); "[]" stands for every item of a list; "...": everything under it too.
enum class Skip {
    Always,
    Selected,        // only the lowest bit
    WhileEmpty,      // only while it has no value
    WithoutTarget,   // only in a send slot that goes nowhere
    Counter,         // only the number after the last '-'
    Own,             // only while it is one of the numbers Cubase gives it by itself
};
struct SkipEntry { std::string_view path; Skip how; const char* why; std::string_view own = {}; };      // own: "0 -1"
inline constexpr SkipEntry kSkipped[] = {
    // shown by other reads
    { "/Node:MListNode/Events",                       Skip::Always,        "the list of parts and pattern events; what is in it counts by itself" },
    { "/Node:MListNode/Events[]:MMidiPartEvent...",   Skip::Always,        "partContent looks at each part" },
    { "/Node:MListNode/Name",                         Skip::Always,        "the track's name" },
    { "channel/Name/String",                          Skip::Always,        "the track's name" },
    { "channel/RecorderBus/Name",                     Skip::Always,        "the track's name" },
    { "device/Volume/Value",                          Skip::Always,        "volume, MIDI track" },
    { "device/Volume/AnchorValue",                    Skip::Always,        "volume as it was before a VCA fader; follows the volume" },
    { "device/Pan/Value",                             Skip::Always,        "pan, MIDI track" },
    { "device/Solo Flags",                            Skip::Always,        "mute and solo, MIDI track" },
    { "channel/Volume/Value",                         Skip::Always,        "volume" },
    { "channel/Volume/AnchorValue",                   Skip::Always,        "volume as it was before a VCA fader; follows the volume" },
    { "channel/Panner/audioComponent",                Skip::Always,        "pan: the values of the panner; which panner it is counts" },
    { "channel/SoloFlag",                             Skip::Always,        "mute and solo" },
    { "/Node:MTrackList/Tracks",                      Skip::Always,        "the tracks in a folder; each is asked for by itself" },
    { "/Node:MTrackList/Name",                        Skip::Always,        "the folder's name" },
    // the project's, not the track's
    { "/Node:MListNode/Domain/Tempo Track...",        Skip::Always,        "the project's tempo track, or that it was written before" },
    { "/Node:MListNode/Domain/Signature Track...",    Skip::Always,        "the project's time signatures" },
    { "/Node:MTrackList/Domain/Tempo Track...",       Skip::Always,        "the project's tempo track, or that it was written before" },
    { "/Node:MTrackList/Domain/Signature Track...",   Skip::Always,        "the project's time signatures" },
    { "/Length",                                      Skip::Always,        "the length of the project" },
    // how it is shown
    { "/Flags",                                       Skip::Selected,      "the track is selected" },
    { "/Height",                                      Skip::Always,        "track height; written once it was drawn" },
    { "/Expanded",                                    Skip::Always,        "folder open or closed" },
    { "/Additional Attributes",                       Skip::WhileEmpty,    "the list of the values below, there with the first of them" },
    { "/Additional Attributes/Farb",                  Skip::Always,        "colour" },
    { "/Additional Attributes/tidm:PTrackIconData...", Skip::Always,       "track picture; written once it was drawn" },
    { "/Additional Attributes/CLVi",                  Skip::Always,        "Key Editor: controller lanes shown" },
    { "/Additional Attributes/CoLa:PControllerLaneSetup...", Skip::Always, "Key Editor: which controller lanes" },
    { "/Additional Attributes/NPad:UTextEditorBuffer", Skip::Always,       "Notepad, made when the track is selected; its text is another value" },
    { "/Additional Attributes/NPad:UTextEditorBuffer/Cursor", Skip::Always, "Notepad: where the text cursor is" },
    { "/Additional Attributes/InPl",                  Skip::Always,        "Edit In-Place: open" },
    { "/Additional Attributes/InPL...",               Skip::Always,        "Edit In-Place: how the editor looks" },
    // automation lanes: made when they are shown. A point in one ("Node/Events[0]") counts by itself.
    { "/Automation:MAutomationNode/Expanded",         Skip::Always,        "lanes shown" },
    { "/Automation:MAutomationNode/Track Device...",  Skip::Always,        "Read and Write, nothing without a point; stays on after an undo" },
    { "/Automation:MAutomationNode/Tracks",           Skip::Always,        "the list of lanes" },
    { "/Automation:MAutomationNode/Tracks[]:MAutomationTrackEvent", Skip::Always, "a lane" },
    { "/Automation:MAutomationNode/Tracks[]:MAutomationTrackEvent/Start", Skip::Always, "a lane" },
    { "/Automation:MAutomationNode/Tracks[]:MAutomationTrackEvent/Length", Skip::Always, "the length of the project" },
    { "/Automation:MAutomationNode/Tracks[]:MAutomationTrackEvent/Height", Skip::Always, "height of a lane" },
    { "/Automation:MAutomationNode/Tracks[]:MAutomationTrackEvent/Tag", Skip::Always, "what a lane shows" },
    { "/Automation:MAutomationNode/Tracks[]:MAutomationTrackEvent/TrackFlags", Skip::Always, "a lane is shown" },
    { "/Automation:MAutomationNode/Tracks[]:MAutomationTrackEvent/Track Device...", Skip::Always, "Read and Write of a lane" },
    { "/Automation:MAutomationNode/Tracks[]:MAutomationTrackEvent/Node:MAutoListNode", Skip::Always, "the list of points" },
    { "/Automation:MAutomationNode/Tracks[]:MAutomationTrackEvent/Node:MAutoListNode/Events", Skip::Always, "the list of points" },
    { "/Automation:MAutomationNode/Tracks[]:MAutomationTrackEvent/Node:MAutoListNode/Domain...", Skip::Always, "the project's tempo and signatures" },
    // made anew by undo and redo
    { "channel/OwnInputBus/Bus UID",                  Skip::Always,        "running number of a bus of the track itself" },
    { "channel/RecorderBus/Bus UID",                  Skip::Always,        "running number of a bus of the track itself" },
    { "channel/StripFolder/Slot[]/Plugin/IDString",   Skip::Counter,       "module and running number" },
    { "channel/InputFilter/Bay Program",              Skip::WhileEmpty,    "preset name, written empty or not at all" },
    { "channel/StripFolder/Slot[]/Plugin/Bay Program", Skip::WhileEmpty,   "preset name, written empty or not at all" },
    { "channel/SendFolder/Slot[]/Panner...",          Skip::WithoutTarget, "other arrangements and another panner once a send was in the slot; Active is 1 in a channel made anew" },
    { "channel/foldbackSendFolder/Slot[]/Panner/Active", Skip::WithoutTarget, "0 in a new channel, 1 in one made anew" },
    { "channel/directRoutingFolder/Slot[]/Panner/Active", Skip::WithoutTarget, "0 in a new channel, 1 in one made anew" },
    // left behind by an instrument that was in the track. While it is there the plug-in counts.
    { "channel/OwnInputBus/Name",                     Skip::Always,        "the bus is called as the instrument" },
    { "channel/OwnInputBus/Input Arrangement/Type...", Skip::Always,       "as wide as the instrument, before without speakers" },
    { "channel/OwnInputBus/Output Arrangement/Type...", Skip::Always,      "as wide as the instrument" },
    { "channel/RecorderBus/Input Arrangement/Type...", Skip::Always,       "as wide as the instrument" },
    { "channel/RecorderBus/Output Arrangement/Type...", Skip::Always,      "as wide as the instrument" },
    { "channel/Panner/Audio Input Arrangement[]/Type...", Skip::Always,    "as wide as the instrument" },
    { "channel/StripFolder/Slot[]/Patcher/Input Connections...", Skip::Always, "a module of the strip, wired as wide as the channel" },
    { "channel/StripFolder/Slot[]/Patcher/Prev Output Connections...", Skip::Always, "a module of the strip, wired as wide as the channel" },
    { "channel/Panner/PannerType/Value",              Skip::Own,           "3 without speakers, 2 when they come; another panner is a choice", "3 2" },
    { "channel/Midi Channel/selectedOutput",          Skip::Own,           "the MIDI input of the instrument: 0 the first, -1 when it goes; another one is a choice", "0 -1" },
    { "/Additional Attributes/Insp",                  Skip::Always,        "Inspector: its memory is made when the track is selected" },
    { "/Additional Attributes/Insp/LastSelectedChannel...", Skip::Always,  "Inspector: the channel last selected" },
    // "no effect" in Cubase's language, in one encoding or another. With an effect in the slot the class is another one.
    { "device/Midi Sends[]:PMidiEffectBase/Name",     Skip::Always,        "an empty MIDI send" },
    { "device/AdditionalSends/Midi Sends[]:PMidiEffectBase/Name", Skip::Always, "an empty MIDI send" },
    { "device/MidiInsertFolder/Midi Inserts[]:PMidiEffectBase/Name", Skip::Always, "an empty MIDI insert" },
    { "channel/Midi Channel/Midi Sends[]:PMidiEffectBase/Name", Skip::Always, "an empty MIDI send" },
    { "channel/Midi Channel/AdditionalSends/Midi Sends[]:PMidiEffectBase/Name", Skip::Always, "an empty MIDI send" },
    { "channel/Midi Channel/MidiInsertFolder/Midi Inserts[]:PMidiEffectBase/Name", Skip::Always, "an empty MIDI insert" },
};
// Set by Cubase some milliseconds after the track is there: values of the modules in the channel strip.
inline constexpr std::string_view kFinished = "channel/StripFolder/Slot[]/Plugin/audioComponent";
// The number of a device node, new with every channel. It is in some sixty places and nowhere a setting.
inline constexpr std::string_view kNodeNumber = "/RuntimeID";

// "/Track Device:MInstrumentTrack/DeviceAttributes/Volume" -> "channel/Volume", "/Track Device:MMidiTrack/Pan" -> "device/Pan"
inline std::string shortPath(std::string_view path)
{
    constexpr std::string_view device = "/Track Device:", channel = "/DeviceAttributes";
    if (!path.starts_with(device)) return std::string(path);
    const size_t end = path.find('/', device.size());
    if (end == std::string_view::npos) return "device";
    std::string_view rest = path.substr(end);
    if (rest == channel) return "channel";
    return rest.starts_with(channel) && rest[channel.size()] == '/' ? "channel" + std::string(rest.substr(channel.size())) : "device" + std::string(rest);
}
// "Slot[3]" -> "Slot[]"
inline std::string withoutNumbers(std::string_view path)
{
    std::string s;
    s.reserve(path.size());
    bool in = false;
    for (char c : path) {
        if (c == ']') in = false;
        if (!in) s += c;
        if (c == '[') in = true;
    }
    return s;
}

class TrackPicture {
public:
    // False: `xml` is not whole.
    bool take(std::string_view xml)
    {
        std::unordered_map<std::string, std::string> all;
        const bool whole = XmlValues::walk(xml, [&](const std::string& path, std::string_view value) {
            constexpr std::string_view parts = "/Node:MListNode/Events[";   // early: a part may have thousands of notes
            if (path.starts_with(parts) && path.find("]:MMidiPartEvent") == path.find(']')) return;
            if (path.starts_with("/Node:MTrackList/Tracks[")) return;       // a folder: whole tracks with all that is on them
            const auto [it, isNew] = all.emplace(shortPath(path), value);
            if (!isNew) (it->second += '\n') += value;   // the same name twice: both count
        }, /*numbered=*/true);
        values_.clear();
        if (!whole) return false;
        for (const auto& [path, value] : all) {
            std::string v = value;
            if (counts(all, path, v)) values_.emplace(&*names().insert(path).first, hash(v));
        }
        return true;
    }
    bool taken() const { return !values_.empty(); }
    // Takes over kFinished from a picture of the same track a moment later, and nothing else.
    void finishFrom(const TrackPicture& later)
    {
        for (auto& [name, value] : values_)
            if (withoutNumbers(*name) == kFinished)
                if (const auto it = later.values_.find(name); it != later.values_.end()) value = it->second;
    }

    // The first thing that is in `now` and not here, or not the same, or is gone; empty: nothing.
    std::string firstOther(const TrackPicture& now) const
    {
        std::string added, changed, gone;                // the least path of each: the same answer every time
        auto least = [](std::string& s, const std::string& path) { if (s.empty() || path < s) s = path; };
        for (const auto& [name, value] : now.values_) {
            const auto it = values_.find(name);
            if (it == values_.end()) least(added, *name);
            else if (it->second != value) least(changed, *name);
        }
        if (!changed.empty()) return changed;
        if (!added.empty()) return added;
        for (const auto& [name, value] : values_)
            if (!now.values_.contains(name)) least(gone, *name);
        return gone.empty() ? gone : gone + " is gone";
    }

private:
    // A path is stored once for all pictures; it is in there for good (some thousand in all).
    static std::unordered_set<std::string>& names() { static auto& s = *new std::unordered_set<std::string>; return s; }
    static uint64_t hash(std::string_view s)             // FNV-1a
    {
        uint64_t h = 14695981039346656037ull;
        for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
        return h;
    }
    // False: not looked at. `value` becomes the part of it that counts.
    static bool counts(const std::unordered_map<std::string, std::string>& all, const std::string& path, std::string& value)
    {
        if (path.ends_with(kNodeNumber)) return false;
        const std::string plain = withoutNumbers(path);
        for (const SkipEntry& e : kSkipped) {
            const bool under = e.path.ends_with("...");
            const std::string_view p = under ? e.path.substr(0, e.path.size() - 3) : e.path;
            if (under ? !(plain.starts_with(p) && (plain.size() == p.size() || std::string_view("/:[").find(plain[p.size()]) != std::string_view::npos)) : plain != p) continue;
            switch (e.how) {
            case Skip::Always:     return false;
            case Skip::WhileEmpty: return !value.empty();
            case Skip::Selected:
                value = std::to_string(std::strtoull(value.c_str(), nullptr, 10) & ~1ull);
                return value != "0";
            case Skip::Counter:
                value.resize(std::min(value.size(), value.rfind('-')));
                return true;
            case Skip::Own:
                return (' ' + std::string(e.own) + ' ').find(' ' + value + ' ') == std::string::npos;
            case Skip::WithoutTarget: {
                const auto to = all.find(path.substr(0, path.rfind("/Panner/")) + "/Output/Value");
                return to == all.end() || to->second != "0";
            }
            }
        }
        return true;
    }

    std::unordered_map<const std::string*, uint64_t> values_;
};

} // namespace cucu::service::arrange::logic
