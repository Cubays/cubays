// Offline selftest for the pure half of cubays.exp.arrange's partContent and trackContent
// (service_arrange_content_logic.h): the XML taken apart, what counts as other than new, and the number of shared copies.
// No Cubase.
#include <cstdio>
#include <string>
#include <vector>
#include "service_arrange_picture_logic.h"
#include "service_arrange_print_logic.h"
#include "service_arrange_tree_logic.h"

using namespace cucu::service::arrange::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static std::string note(const char* pitch, const char* more = "")
{
    return std::string("<obj class=\"MMidiNote\" ID=\"77\"><float name=\"Start\" value=\"480\"/><int name=\"Data1\" value=\"") + pitch +
           "\"/><int name=\"Flags\" value=\"0\"/>" + more + "</obj>";
}
static std::string part(const std::string& events, const char* transpose = "0", const char* more = "")
{
    return std::string("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<Part>\n <float name=\"Start\" value=\"0\"/>\n <int name=\"Transpose\" value=\"") +
           transpose + "\"/>\n " + more + "<obj class=\"MMidiPart\" name=\"Node\" ID=\"1234\">\n  <list name=\"Events\" type=\"obj\">" + events +
           "</list>\n  <string name=\"Name\" value=\"a &gt; b > c\" wide=\"true\"/>\n </obj>\n</Part>\n";
}

static std::vector<std::string> values(std::string_view xml, bool& ok)
{
    std::vector<std::string> v;
    ok = XmlValues::walk(xml, [&](const std::string& path, std::string_view value) { v.push_back(path + "=" + std::string(value)); });
    return v;
}

static void testWalk()
{
    bool ok = false;
    const auto v = values(part(note("60")), ok);
    CHECK(ok && v.size() == 9);
    CHECK(v[0] == "/Start=0" && v[1] == "/Transpose=0" && v[2] == "/Node:MMidiPart=" && v[3] == "/Node:MMidiPart/Events=");
    CHECK(v[4] == "/Node:MMidiPart/Events[]:MMidiNote=" && v[6] == "/Node:MMidiPart/Events[]:MMidiNote/Data1=60");
    CHECK(v[8] == "/Node:MMidiPart/Name=a &gt; b > c");   // a '>' in a value ends no tag

    // Values written as text, members, plain items, items that point to an object, an object that was written before.
    const auto w = values("<R><member name=\"M\"><bin name=\"B\">\n 0A0B \n</bin></member><list name=\"L\" type=\"int\"><item value=\"5\"/></list>"
                          "<list name=\"O\" type=\"obj\"><item value=\"991\"/></list><obj name=\"P\" ID=\"991\"/><member name=\"E\"/></R>", ok);
    CHECK(ok && w.size() == 8);
    CHECK(w[0] == "/M=" && w[1] == "/M/B=0A0B" && w[3] == "/L[]=5" && w[5] == "/O[]=ref" && w[6] == "/P=ref" && w[7] == "/E=");

    for (const char* bad : { "", "text", "<R>", "<R><a></R>", "<R></R><R></R>", "<R><int name=\"x", "</R>", "<>" }) {
        values(bad, ok);
        CHECK(!ok);
    }
    const std::string whole = part(note("60"));
    int cut = 0;
    for (size_t n = 0; n + 2 < whole.size(); ++n) { values(std::string_view(whole).substr(0, n), ok); cut += ok; }
    CHECK(cut == 0);   // a text that was cut off anywhere is never taken for a whole one
}

static uint64_t print(std::initializer_list<std::string> objects)
{
    Print p;
    for (const std::string& xml : objects) if (!p.add(xml)) return 0;
    return p.value();
}

static void testPrint()
{
    const auto one = [](std::string s, const char* from, const char* to) { return s.replace(s.find(from), std::string(from).size(), to); };
    const std::string p = part(note("60") + note("64"));
    const uint64_t was = print({ p });
    CHECK(was && was == print({ p }) && was == print({ one(one(p, "ID=\"1234\"", "ID=\"9\""), "ID=\"77\"", "ID=\"8\"") }));
    CHECK(was == print({ one(p, "\"Flags\" value=\"0\"", "\"Flags\" value=\"1\"") }) && was != print({ one(p, "\"Flags\" value=\"0\"", "\"Flags\" value=\"2\"") }));
    CHECK(was != print({ one(p, "\"60\"", "\"61\"") }) && was != print({ part(note("64") + note("60")) }) && was != print({ part(note("60")) }));
    CHECK(was != print({ part(note("60") + note("64"), "0", "<int name=\"Farb\" value=\"3\"/>") }) && was != print({ part(note("60", "<obj class=\"MArticulationProvider\" name=\"Node\" ID=\"5\"/>") + note("64")) }));
    const auto tempo = [](const char* bpm) { return part("", "0", (std::string("<member name=\"Domain\"><int name=\"BPM\" value=\"") + bpm + "\"/></member>").c_str()); };
    CHECK(print({ tempo("120") }) == print({ tempo("90") }));
    const auto sound = [](const char* id, const char* more) { return part("", "0", (std::string("<string name=\"AssetOID\" value=\"") + id + "\"/><member name=\"Additional Attributes\">" + more + "</member>").c_str()); };
    CHECK(print({ sound("4FC4", "") }) == print({ sound("4FC4", "<member name=\"AUID\"><list name=\"UID\" type=\"string\"><item value=\"4FC4\"/></list></member>") }));     // written at the first save
    CHECK(print({ sound("4FC4", "") }) == print({ sound("4FC4", "<member name=\"SampleEditorModelData\"><float name=\"Zoom Left\" value=\"1.7\"/></member>") }));
    CHECK(print({ sound("4FC4", "") }) != print({ sound("4FC5", "") }));
    CHECK(was != print({ p, p }) && print({ p, part("") }) != print({ part(""), p }) && print({}) != 0 && print({}) != was);
    CHECK(print({ p.substr(0, p.size() - 3) }) == 0);
}

static void testMatches()
{
    CHECK(matches("/a", "/a") && !matches("/a", "/ab") && !matches("/ab", "/a") && matches("*", "") && matches("/a*", "/a"));
    CHECK(matches("/a*/c", "/a/b/c") && matches("*/Data1", "/x[]:N/Data1") && !matches("*/Data1", "/x/Data12") && matches("*b*b", "/ab/ab"));
}

static void testOther()
{
    NewObject fresh{ "/Start", "*:MMidiPart/Name", "*[]:MMidiNote/Start", "*[]:MMidiNote/Data1" };
    CHECK(fresh.learn(part(note("60"))));
    std::string other = "x";
    CHECK(fresh.firstOther(part(note("60")), other) && other.empty());
    CHECK(fresh.firstOther(part(note("61") + note("72")), other) && other.empty());
    CHECK(fresh.firstOther(part(""), other) && other.empty());                   // no notes: as new
    CHECK(fresh.firstOther(part(note("60"), "12"), other) && other == "/Transpose = 12");
    CHECK(fresh.firstOther(part(note("60", "<int name=\"PlayProbability\" value=\"50\"/>")), other) &&
          other == "/Node:MMidiPart/Events[]:MMidiNote/PlayProbability");
    CHECK(fresh.firstOther(part(note("60") + "<obj class=\"MMidiController\" ID=\"3\"/>"), other) &&
          other == "/Node:MMidiPart/Events[]:MMidiController");
    CHECK(fresh.firstOther(part(note("60"), "0", "<member name=\"Additional Attributes\"/>"), other) && other == "/Additional Attributes");
    CHECK(fresh.firstOther("<Part><float name=\"Start\" value=\"0\"/><obj class=\"MMidiPart\" name=\"Node\"><list name=\"Events\"/>"
                           "<string name=\"Name\" value=\"\"/></obj></Part>", other) && other == "/Transpose is missing");
    CHECK(!fresh.firstOther("<Part><int name=\"Transpose\" value=\"12\"/>", other));   // cut off: not told, even with a difference

    // Cubase writes no list for an empty part: a new one has none, one with a plain note has one.
    const std::string bare = "<Part><obj class=\"MMidiPart\" name=\"Node\"><string name=\"Name\" value=\"\"/></obj></Part>";
    const std::string one = "<Part><obj class=\"MMidiPart\" name=\"Node\"><list name=\"Events\" type=\"obj\">" + note("60") +
                            "</list><string name=\"Name\" value=\"\"/></obj></Part>";
    NewObject empty{ "*:MMidiPart/Name", "*:MMidiNote/Start", "*:MMidiNote/Data1" };
    CHECK(empty.learn(bare) && empty.learn("<Object><float name=\"Start\" value=\"0\"/><int name=\"Flags\" value=\"0\"/></Object>",
                                           "/Node:MMidiPart/Events[]:MMidiNote"));
    CHECK(empty.firstOther(one, other) && other == "/Node:MMidiPart/Events");
    empty.allow("/Node:MMidiPart/Events", "");
    CHECK(empty.firstOther(one, other) && other.empty() && empty.firstOther(bare, other) && other.empty());
}

// ---- a track ----
struct Track {                                           // as Cubase writes an instrument track, cut down to what the test needs
    std::string flags, height = "46", colour, notepad, name = "Bass", tempo = "120", parts, node = "10", bus = "64";
    std::string volume = "24517", pan = "3F", panner = "3", midiInput = "0", soloFlag, output = "45", insert = "0", program, moduleId = "EQ-18", band = "0";
    std::string sendTarget[2] = { "0", "0" }, sendActive[2] = { "0", "0" }, sendVolume[2] = { "1", "1" }, sendPanner[2] = { "3", "3" },
                instrumentBus = "SynthBus", width, stripWires, inserted, stripProgram, midiSend = "none",
                midiSendClass = "PMidiEffectBase", stripValues = "02", transpose = "0", lanes;
    std::string automation = obj("MAutomationTrack", "Track Device", value("Read", "0")) + value("Expanded", "0");   // none shown yet

    static std::string value(const std::string& name, const std::string& v) { return "<int name=\"" + name + "\" value=\"" + v + "\"/>"; }
    static std::string maybe(const std::string& name, const std::string& v) { return v.empty() ? "" : value(name, v); }
    static std::string in(const std::string& name, const std::string& all) { return "<member name=\"" + name + "\">" + all + "</member>"; }
    static std::string list(const std::string& name, const std::string& all) { return "<list name=\"" + name + "\" type=\"list\">" + all + "</list>"; }
    static std::string obj(const std::string& cls, const std::string& name, const std::string& all)
    {
        return "<obj class=\"" + cls + "\"" + (name.empty() ? "" : " name=\"" + name + "\"") + " ID=\"5\">" + all + "</obj>";
    }
    std::string xml() const
    {
        std::string sends;
        for (int i = 0; i < 2; ++i)
            sends += "<item>" + value("RuntimeID", node + std::to_string(i)) + in("Volume", value("Value", sendVolume[i])) + in("Output", value("Value", sendTarget[i])) +
                     in("Panner", value("Active", sendActive[i]) + in("PannerType", value("Value", sendPanner[i]))) + "</item>";
        const std::string wide = in("Input Arrangement", width) + in("Output Arrangement", width);
        const std::string channel = value("RuntimeID", node) + in("Name", value("String", name)) + in("Volume", value("Value", volume)) + maybe("SoloFlag", soloFlag) +
            in("InsertFolder", list("Slot", "<item>" + value("State", insert) + in("Patcher", inserted) + "</item>") + value("SeparationPosition", "14")) +
            in("StripFolder", list("Slot", "<item>" + in("Plugin", value("IDString", moduleId) + "<string name=\"Bay Program\" value=\"" + stripProgram + "\"/><bin name=\"audioComponent\">" + stripValues + "</bin>") + in("Patcher", stripWires) + "</item>")) +
            in("EQ", list("Band", "<item>" + value("Gain", band) + "</item><item>" + value("Gain", "0") + "</item>")) +
            in("SendFolder", list("Slot", sends)) + in("Panner", in("PannerType", value("Value", panner)) + "<bin name=\"audioComponent\">\n" + pan + "\n</bin>" +
                                                   list("Audio Input Arrangement", "<item>" + width + "</item>")) +
            in("OwnInputBus", value("Name", instrumentBus) + wide) +
            in("RecorderBus", value("Bus UID", bus) + wide) + in("OutputBusValue", value("Value", output)) + (program.empty() ? "" : in("InputFilter", program)) +
            in("Midi Channel", list("Midi Sends", obj(midiSendClass, "", value("Name", midiSend))) + value("Transpose", transpose) + value("selectedOutput", midiInput));
        return "<Object>" + maybe("Flags", flags) + value("Length", "9") + value("Height", height) +
               obj("MListNode", "Node", value("Name", name) + in("Domain", value("Type", "0") + obj("MTempoTrackEvent", "Tempo Track", value("BPM", tempo))) +
                   (parts.empty() ? "" : list("Events", parts))) +
               obj("MInstrumentTrack", "Track Device", value("Channel ID", "8") + in("DeviceAttributes", channel)) +
               in("Additional Attributes", maybe("Farb", colour) + notepad + lanes) + obj("MAutomationNode", "Automation", automation) + "</Object>";
    }
};

static std::string changed(const Track& now, const Track& then = {})
{
    TrackPicture a, b;
    CHECK(a.take(then.xml()) && b.take(now.xml()) && a.taken());
    return a.firstOther(b);
}
#define SAME(field, v) do { Track t; t.field = v; const std::string what = changed(t); CHECK(what.empty()); if (!what.empty()) std::printf("  %s\n", what.c_str()); } while (0)
#define OTHER(field, v, path) do { Track t; t.field = v; const std::string what = changed(t); CHECK(what == path); if (what != path) std::printf("  \"%s\"\n", what.c_str()); } while (0)

// For each entry of kSkipped: what it is for passes, and the real change next to it is seen.
static void testTrack()
{
    SAME(name, "Lead");
    SAME(tempo, "90");
    SAME(node, "77");
    SAME(flags, "1");                    OTHER(flags, "9", "/Flags");                 // selected; a bit besides it
    SAME(flags, "0");
    SAME(height, "90");
    SAME(colour, "41");
    SAME(volume, "1");                   OTHER(output, "46", "channel/OutputBusValue/Value");
    SAME(pan, "00");                     OTHER(panner, "4", "channel/Panner/PannerType/Value");
    SAME(soloFlag, "1");
    OTHER(insert, "1", "channel/InsertFolder/Slot[0]/State");
    OTHER(band, "3", "channel/EQ/Band[0]/Gain");
    SAME(bus, "69");
    SAME(moduleId, "EQ-21");             OTHER(moduleId, "Comp-18", "channel/StripFolder/Slot[0]/Plugin/IDString");
                                         OTHER(stripProgram, "Warm", "channel/StripFolder/Slot[0]/Plugin/Bay Program");
                                         OTHER(stripValues, "03", "channel/StripFolder/Slot[0]/Plugin/audioComponent");
    SAME(sendActive[1], "1");           OTHER(sendTarget[1], "80", "channel/SendFolder/Slot[1]/Output/Value");
                                         OTHER(sendVolume[1], "0", "channel/SendFolder/Slot[1]/Volume/Value");
    SAME(sendPanner[1], "8");                                                           // the slot goes nowhere; with a target see below
    // Left behind by an instrument. Nobody can have chosen it: the names and widths come from the instrument, which counts itself while
    // it is there, and of the two choices only the numbers Cubase gives without being asked pass (measured 16.0.10: 3 -> 2, 0 -> -1).
    SAME(instrumentBus, "Vital");
    SAME(width, Track::list("Type", "<item value=\"1\"/><item value=\"2\"/>"));
    SAME(panner, "2");
    SAME(midiInput, "-1");               OTHER(midiInput, "1", "channel/Midi Channel/selectedOutput");
    const std::string wires = Track::list("Input Connections", "<item>" + Track::value("Input Speaker Type", "1") + "</item>") +
                              Track::list("Prev Output Connections", "<item>" + Track::value("Prev Output Speaker Type", "1") + "</item>");
    SAME(stripWires, wires);             OTHER(inserted, wires, "channel/InsertFolder/Slot[0]/Patcher/Input Connections");    // an insert's is his
                                         OTHER(stripWires, Track::list("Output Connections", ""), "channel/StripFolder/Slot[0]/Patcher/Output Connections");
    SAME(midiSend, "nichts");            OTHER(midiSendClass, "MidiEcho", "channel/Midi Channel/Midi Sends[0]:MidiEcho");
                                         OTHER(transpose, "12", "channel/Midi Channel/Transpose");
    OTHER(program, Track::value("Gain", "2"), "channel/InputFilter");

    // The notepad: its being there and the cursor are nothing, a text is his.
    const std::string cursor = Track::value("Cursor", "0");
    SAME(notepad, Track::obj("UTextEditorBuffer", "NPad", cursor));
    OTHER(notepad, Track::obj("UTextEditorBuffer", "NPad", cursor + Track::value("Text", "do not delete")), "/Additional Attributes/NPad:UTextEditorBuffer/Text");
    SAME(lanes, Track::obj("PControllerLaneSetup", "CoLa", Track::list("LaneInfo", Track::obj("TControllerLaneDef", "", Track::value("Height", "80")))) + Track::value("CLVi", "1"));
    OTHER(lanes, Track::obj("MAutomationNode", "Auto", ""), "/Additional Attributes/Auto:MAutomationNode");

    SAME(lanes, Track::in("Insp", Track::list("LastSelectedChannel", "<item value=\"0\"/>")));
    OTHER(lanes, Track::in("Insp", Track::value("Quantize", "1")), "/Additional Attributes/Insp/Quantize");
    SAME(lanes, Track::value("InPl", "1"));
    SAME(lanes, Track::in("InPL", Track::value("Vertical Zoom", "2")));
    OTHER(lanes, Track::value("InPLx", "1"), "/Additional Attributes/InPLx");

    // Automation: a lane, how it is shown and Read are nothing, a point is something; so is what is not known of a lane.
    auto lane = [](const std::string& points, const std::string& more = "") {
        return Track::list("Tracks", Track::obj("MAutomationTrackEvent", "", Track::value("Start", "0") + Track::value("Length", "9") +
                   Track::obj("MAutoListNode", "Node", Track::in("Domain", Track::value("Type", "0")) + points) +
                   Track::obj("MAutomationTrack", "Track Device", Track::value("Read", "1") + Track::value("Write", "0")) + Track::value("Height", "46") +
                   Track::value("Tag", "1025") + Track::value("TrackFlags", "4") + more)) +
               "<obj name=\"Track Device\" ID=\"5\"/>" + Track::value("Expanded", "1");
    };
    const std::string events = "/Automation:MAutomationNode/Tracks[0]:MAutomationTrackEvent";
    SAME(automation, lane(""));
    SAME(automation, lane(Track::list("Events", "")));
    OTHER(automation, lane(Track::list("Events", Track::obj("MParamEvent", "", Track::value("Value", "1")))), events + "/Node:MAutoListNode/Events[0]:MParamEvent");
    OTHER(automation, lane("", Track::value("Unknown", "1")), events + "/Unknown");

    // Parts are looked at one by one, a pattern event beside them counts here.
    const std::string part = Track::obj("MMidiPartEvent", "", Track::value("Transpose", "3") + Track::list("Events", Track::obj("MMidiNote", "", "")));
    SAME(parts, part);
    SAME(parts, part + part);
    OTHER(parts, part + Track::obj("PatternEvent", "", ""), "/Node:MListNode/Events[1]:PatternEvent");

    // A send with a target: both `Active` and a level of nothing count.
    Track with;
    with.sendTarget[0] = "80";
    Track off = with;
    off.sendActive[0] = "1";
    CHECK(changed(off, with) == "channel/SendFolder/Slot[0]/Panner/Active" && changed(with, with).empty());
    off = with;
    off.sendPanner[0] = "8";
    CHECK(changed(off, with) == "channel/SendFolder/Slot[0]/Panner/PannerType/Value");
    off = with;
    off.sendVolume[0] = "0";
    CHECK(changed(off, with) == "channel/SendFolder/Slot[0]/Volume/Value");
    // The same value in another place is another thing.
    Track second = with;
    std::swap(second.sendTarget[0], second.sendTarget[1]);
    CHECK(!changed(second, with).empty());
    // A value that is gone.
    Track patterned;
    patterned.lanes = Track::value("Locked", "1");
    CHECK(changed({}, patterned) == "/Additional Attributes/Locked is gone");

    // Cubase finishes the strip a moment later: that is no change, what the user did meanwhile is one.
    Track early, late, touched;
    early.stripValues = "00";
    late.stripValues = touched.stripValues = "02";
    touched.output = "46";
    TrackPicture first, then, busy;
    CHECK(first.take(early.xml()) && then.take(late.xml()) && busy.take(touched.xml()));
    CHECK(first.firstOther(then) == "channel/StripFolder/Slot[0]/Plugin/audioComponent");
    TrackPicture other = first;
    first.finishFrom(then);
    CHECK(first.firstOther(then).empty() && first.firstOther(busy) == "channel/OutputBusValue/Value");
    other.finishFrom(busy);
    CHECK(other.firstOther(busy) == "channel/OutputBusValue/Value");

    TrackPicture cut;
    const std::string whole = Track{}.xml();
    CHECK(!cut.take(std::string_view(whole).substr(0, whole.size() - 3)) && !cut.taken());
    CHECK(shortPath("/Track Device:MMidiTrack/Pan/Value") == "device/Pan/Value" && shortPath("/Track Device:MMidiTrack") == "device");
    CHECK(shortPath("/Track Device:X/DeviceAttributes") == "channel" && shortPath("/Track Device:X/DeviceAttributesX/a") == "device/DeviceAttributesX/a");
    CHECK(shortPath("/Node:MListNode/Name") == "/Node:MListNode/Name" && withoutNumbers("a[12]/b[3]:C/d") == "a[]/b[]:C/d");

    // The same name twice in one object: a change of the second is seen too.
    TrackPicture a, b;
    CHECK(a.take("<O><int name=\"x\" value=\"1\"/><int name=\"x\" value=\"2\"/></O>") && b.take("<O><int name=\"x\" value=\"1\"/><int name=\"x\" value=\"3\"/></O>"));
    CHECK(a.firstOther(b) == "/x");
}

// A folder: the tracks in it, open or closed and its name are nothing, a setting of its own is something.
static void testFolder()
{
    auto folder = [](const std::string& tracks, const std::string& more = "", const std::string& name = "F") {
        return "<Object>" +
               Track::obj("MTrackList", "Node", Track::value("Name", name) + Track::in("Domain", Track::value("Type", "0")) + tracks) + more + "</Object>";
    };
    auto other = [&](const std::string& now) {
        TrackPicture a, b;
        CHECK(a.take(folder("")) && b.take(now) && a.taken());
        return a.firstOther(b);
    };
    const std::string tracks = Track::list("Tracks", Track::obj("MAudioTrackEvent", "", Track::value("Flags", "9")) + Track::obj("MFolderTrack", "", ""));
    CHECK(other(folder(tracks)).empty() && other(folder(Track::list("Tracks", ""))).empty());
    CHECK(other(folder("", Track::value("Expanded", "1"), "G")).empty());
    CHECK(other(folder("", Track::value("EditGroup", "1"))) == "/EditGroup");
    CHECK(other(folder("", Track::in("Additional Attributes", Track::value("Farb", "3")))).empty());
    CHECK(other(folder("", Track::in("Additional Attributes", Track::value("Locked", "3")))) == "/Additional Attributes/Locked");
}

static void testTail()
{
    CHECK(tailOf("abc", 10) == "abc" && tailOf("0123456789", 6) == "...789");
    CHECK(tailOf("aaaa\xE4\xB8\xAD" "b", 6) == "...b");   // no half character
}

static void testShared()
{
    CHECK(sharedPlaces(1, 1, false) == 1 && sharedPlaces(4, 4, false) == 4);
    CHECK(sharedPlaces(1, 3, false) == 1);   // the undo history holds two that were deleted
    CHECK(sharedPlaces(2, 2, true) == 2 && sharedPlaces(2, 3, true) == 0 && sharedPlaces(1, 2, true) == -1 && sharedPlaces(1, 1, true) == 1);
    CHECK(sharedPlaces(0, 1, false) == -1 && sharedPlaces(2, 1, false) == -1);
}

static void testTree()
{
    auto in = [](int folder) { TreeTrack t; t.folder = folder; return t; };
    auto synth = [&](int folder) { TreeTrack t = in(folder); t.instrument = true; return t; };
    std::vector<TreeTrack> all;
    all.push_back(in(-1));                                   // 0: a closed folder
    all[0].closed = all[0].io = true;
    all.push_back(in(0));                                    // 1: a folder in it, open
    all.push_back(in(1));                                    // 2
    all.push_back(in(-1));                                   // 3: a stack, with what it keeps for itself
    all[3].stack = true;
    all.push_back(in(3));                                    // 4: its MIDI track
    all[4].banned = true;
    all.push_back(synth(3));                                 // 5
    all.push_back(in(3));                                    // 6: an audio track in it
    all.push_back(synth(3));                                 // 7: hidden, the stack plays it all the same
    all[7].hidden = true;
    all.push_back(in(3));                                    // 8: a folder in the stack
    all.push_back(synth(8));                                 // 9
    all.push_back(in(-1));                                   // 10: hidden folder, open
    all[10].hidden = true;
    all.push_back(synth(10));                                // 11
    for (int i = 0; i < 8; ++i) all.push_back(synth(3));     // 12..19: the last two are too many for the stack
    all[3].upper = true;
    all[11].upper = true;                                    // its folder says it
    answer(all);
    CHECK(all[3].upper && all[5].upper && all[12].upper && !all[0].upper && !all[1].upper && !all[11].upper);
    const bool listed[] = { true, false, false, true, false, true, true, false, true, true, false, false };
    for (size_t i = 0; i < 12; ++i) CHECK(all[i].listed == listed[i]);
    CHECK(all[5].layer == 1 && all[7].layer == 2 && all[12].layer == 3 && all[17].layer == 8 && !all[18].layer && !all[19].layer);
    CHECK(!all[6].layer && !all[9].layer && !all[11].layer && !all[3].layer);
    CHECK(all[0].io && all[1].io && all[2].io && !all[3].io && !all[5].io);
    std::vector<TreeTrack> none;
    answer(none);
    CHECK(none.empty());
}

int main()
{
    testTree();
    testWalk();
    testPrint();
    testMatches();
    testOther();
    testTrack();
    testFolder();
    testTail();
    testShared();
    std::printf("service_arrange_content selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
