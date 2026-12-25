// partContent, trackContent, partPrint and trackPrint of cubays.exp.arrange: does an object hold anything the other reads do not show? Cubase writes
// it out as it would save it, and that is held against a new one (service_arrange_content_logic.h). So whatever Cubase
// keeps in it is looked at, also what nobody thought of here.
#include <windows.h>
#include <utility>
#include "cubase.h"
#include "model.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_arrange_internal.h"
#include "service_arrange_picture_logic.h"
#include "service_arrange_print_logic.h"

namespace cucu::service::arrange {

namespace {

const std::string kEvents = "/Node:MMidiPart/Events[]";
constexpr const char* kNotTold = "Cubase did not write the part out";

// A part and a note as this service makes them, in no project, are what a new one is.
bool learnNewPart(const Project& project, const PartRef& like, NewObject& fresh)
{
    CubaseTimeMap map(project.iface);
    const Ref list = contextFor(project.iface, like.track.object), content = contextFor(project.iface, like.object);
    CuArrNote n{};
    n.pitch = 60;
    n.velocity = 100;
    n.lengthPpq = 1;
    const Ref part = newPart(map, like.track.object, list.p, { 0, 4 }, u"");
    const Ref note = newNote(map, content.p, n);
    std::string partXml, noteXml;
    fresh.allow(kEvents.substr(0, kEvents.size() - 2), {});             // Cubase writes no list for an empty part
    fresh.expect(kEvents + ":MMidiNote/pitchFlags", "32");              // set by Cubase for every note in a project
    return part && note && writeXml(part.p, partXml) && writeXml(note.p, noteXml) && fresh.learn(partXml) &&
           fresh.learn(noteXml, kEvents + ":MMidiNote");
}

// And the controllers, as controllerList shows them: where, which, how much, muted, how it goes on to the next one.
bool learnControllers(const Project& project, const PartRef& like, NewObject& fresh)
{
    CubaseTimeMap map(project.iface);
    const Ref content = contextFor(project.iface, like.object);
    for (uint8_t kind = CU_ARR_CTL_CC; kind <= CU_ARR_CTL_PROGRAM; ++kind) {
        CuArrController e{};
        e.kind = kind;
        e.number = hasNumber(kind) ? 1 : 0;
        e.value = 1;
        e.curveX = e.curveY = 0.5f;
        e.curveWeight = 1;
        std::string at;
        for (uint32_t way : { 0u, static_cast<uint32_t>(CU_ARR_CTL_RAMP), static_cast<uint32_t>(CU_ARR_CTL_CURVED) }) {
            if (way && kind == CU_ARR_CTL_PROGRAM) break;
            e.flags = way;
            const Ref event = newController(map, content.p, e);
            std::string xml;
            if (!event || !writeXml(event.p, xml)) return false;
            at = kEvents + ":" + cb::className(eventOfObject(event.p));
            if (!fresh.learn(xml, at)) return false;
        }
        for (const char* shown : { "/Start", "/Data1", "/Data2", "/Channel", "/HrData", "/Curve:MParamEventCurveRationalBezier/x",
                                   "/Curve:MParamEventCurveRationalBezier/y", "/Curve:MParamEventCurveRationalBezier/w" }) fresh.ignore(at + shown);
        fresh.expect(at + "/Flags", "2");                               // muted
    }
    return true;
}

int32_t placesOf(const Project& project, void* part)
{
    void* content = contentOf(part);
    if (!content || cb::className(content) != "MMidiPart") return -1;
    int found = 0;
    bool versions = false;
    for (void* track : allTracks(project.iface)) {
        versions = versions || hasVersions(track);
        if (!holdsParts(kindOfTrack(eventOfObject(track)))) continue;
        for (void* event : childrenOf(track)) found += isPart(event) && contentOf(event) == content;
    }
    return sharedPlaces(found, holdersOf(content), versions);
}

// The tracks trackCreate made, as they were right after it. In the project they were made in: they end with it.
struct NewTrack { TrackPicture picture; bool finished = false, gone = false; ULONGLONG since = 0; int ticks = 0; };
struct Pictures {
    uint64_t project = 0;
    std::unordered_map<CuTrack, NewTrack> of;
    int ticker = 0;
};
Pictures& g_pictures = *new Pictures;   // UI thread; heap-allocated: lives until OS exit
constexpr ULONGLONG kFinishMs = 500;    // Cubase takes less than a tenth of it, and needs its idle timer to run
constexpr int kFinishTicks = 5;

bool takePicture(void* track, TrackPicture& out)
{
    std::string xml;
    return writeXml(track, xml) && out.take(xml);
}

} // namespace

int contentOfPart(CuArrPartId id, CuArrPartContent* out)
{
    if (!abi::sizeOk(out, offsetof(CuArrPartContent, hiddenContent))) return CU_ARR_BAD_ARG;    // the first version ends there
    return reading("partContent", [&](const Project& project) -> int {
        PartRef part;
        if (Verdict v = findPart(id, part); !v.ok()) return v.status;
        NewObject fresh{ "/Start", "/Length", "*:MMidiPart/Name", kEvents + ":MMidiNote/Start", kEvents + ":MMidiNote/Length",
                         kEvents + ":MMidiNote/Data1", kEvents + ":MMidiNote/Channel",
                         kEvents + ":MMidiNote/Data2", kEvents + ":MMidiNote/HrData" };   // the velocity, twice
        std::string xml, other;
        CuArrPartContent c{};
        const bool told = learnNewPart(project, part, fresh) && writeXml(part.object, xml) && fresh.firstOther(xml, other);
        c.otherContent = !told ? -1 : other.empty() ? 0 : 1;
        c.sharedPlaces = placesOf(project, part.object);
        abi::copyUtf8Z(c.whatUtf8, sizeof c.whatUtf8, told ? tailOf(other, sizeof c.whatUtf8 - 1) : kNotTold);
        std::string hidden;
        const bool toldHidden = told && (!c.otherContent || (learnControllers(project, part, fresh) && fresh.firstOther(xml, hidden)));
        c.hiddenContent = !toldHidden ? -1 : hidden.empty() ? 0 : 1;
        abi::copyUtf8Z(c.hiddenUtf8, sizeof c.hiddenUtf8, toldHidden ? tailOf(hidden, sizeof c.hiddenUtf8 - 1) : kNotTold);
        for (void* event : childrenOf(part.object)) c.controllerCount += isController(event);
        // The object of a note that holds its Note Expression. Articulations of an expression map are not in it.
        c.expressionNotes = told ? countOf(xml, ":MMidiNote/Node:MArticulationProvider") : -1;
        abi::copyOut(out, c);
        return CU_ARR_OK;
    });
}

// Some values of a new channel are set by Cubase a moment later. Only these are taken over then; the rest stays as it was in
// the first turn, so that what the user does in between is seen. A track that was undone meanwhile is finished after its Redo.
void finishPictures()
{
    bool waiting = false;
    for (auto& [track, made] : g_pictures.of) {
        if (made.finished) continue;
        if (++made.ticks < kFinishTicks || GetTickCount64() - made.since < kFinishMs) { waiting = true; continue; }
        made.finished = true;
        guarded([&] {
            TrackRef t;
            TrackPicture now;
            if (model::projectSerial() != g_pictures.project) return;
            const bool wasGone = std::exchange(made.gone, !findTrack(track, t).ok());
            if (made.gone || wasGone) {
                made.finished = false;
                made.since = GetTickCount64();
                made.ticks = 0;
                waiting = true;
            } else if (takePicture(t.object, now)) {
                made.picture.finishFrom(now);
            }
        });
    }
    if (waiting) return;
    removeTicker(g_pictures.ticker);
    g_pictures.ticker = 0;
}

// Not in the edit itself: Cubase completes the track in its commit. The user has done nothing by the next UI turn.
void rememberNewTrack(CuTrack track, uint64_t project)
{
    postToUi([track, project] {
        guarded([&] {
            TrackRef t;
            NewTrack made;
            if (model::projectSerial() != project || !findTrack(track, t).ok()) return;   // taken back meanwhile
            if (g_pictures.project != project) {
                g_pictures.of.clear();
                g_pictures.project = project;
            }
            if (!takePicture(t.object, made.picture)) return;
            made.since = GetTickCount64();
            g_pictures.of.insert_or_assign(track, std::move(made));
            if (!g_pictures.ticker) g_pictures.ticker = addTicker(finishPictures, "arrange: new tracks");
        });
    });
}

int contentOfTrack(CuTrack track, CuArrTrackContent* out)
{
    if (!abi::sizeOk(out, sizeof(CuArrTrackContent))) return CU_ARR_BAD_ARG;
    return reading("trackContent", [&](const Project& project) -> int {
        TrackRef t;
        if (Verdict v = findTrack(track, t); !v.ok()) return v.status;
        const auto then = g_pictures.project == project.id ? g_pictures.of.find(track) : g_pictures.of.end();
        TrackPicture now;
        CuArrTrackContent c{};
        c.otherContent = -1;
        std::string what;
        if (then == g_pictures.of.end()) what = "not made by trackCreate since the project became active, or only just now";
        else if (!then->second.finished) what = "the track was made only just now";
        else if (!takePicture(t.object, now)) what = "Cubase did not write the track out";
        else c.otherContent = (what = then->second.picture.firstOther(now)).empty() ? 0 : 1;
        abi::copyUtf8Z(c.whatUtf8, sizeof c.whatUtf8, tailOf(what, sizeof c.whatUtf8 - 1));
        abi::copyOut(out, c);
        return CU_ARR_OK;
    });
}

int printOf(const std::vector<void*>& objects, uint64_t* out)
{
    Print print;
    std::string xml;
    for (void* object : objects)
        if (!writeXml(object, xml) || !print.add(xml)) return CU_ARR_FAILED;
    *out = print.value();
    return CU_ARR_OK;
}

int printOfPart(CuArrPartId id, uint64_t* out)
{
    if (!out) return CU_ARR_BAD_ARG;
    *out = 0;
    return reading("partPrint", [&](const Project&) -> int {
        PartRef part;
        if (Verdict v = findPart(id, part); !v.ok()) return v.status;
        return printOf({ part.object }, out);
    });
}

int printOfTrack(CuTrack track, uint64_t* out)
{
    if (!out) return CU_ARR_BAD_ARG;
    *out = 0;
    return reading("trackPrint", [&](const Project&) -> int {
        TrackRef t;
        if (Verdict v = findTrack(track, t); !v.ok()) return v.status;
        void* own = midiTrackOf(t.object);                              // of a stack: its own parts
        return printOf(childrenOf(own ? own : t.object), out);
    });
}

} // namespace cucu::service::arrange
